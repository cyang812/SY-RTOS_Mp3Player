# SY-RTOS MP3 Player — Project Requirements & Handoff

> Superseded planning input. Follow the [approved design](docs/superpowers/specs/2026-11-20-sy-rtos-mp3-player-design.md)
> and [Phase 1 plan](docs/superpowers/plans/2026-11-20-sd-mp3-playback.md).
> The old tone -> flash MP3 -> SD sequence below is not the active milestone
> sequence; the first application milestone is SD-card MP3 playback.

## 1. Goal

Build a real-time stereo MP3 player on **STM32F746G-DISCO** (`STM32F746NGH6`, Cortex-M7) in a **standalone repository**, powered by the custom **SY-RTOS** kernel (`D:\repos\SY-RTOS\kernel`) and built with **C + IAR Embedded Workbench for Arm** (`ST-LINK/SWD`).

Keep implementation lean and incremental: agree on each stage before coding, verify the IAR build at every stage, and leave flashing/reset/hardware debugging user-owned unless explicitly authorized.

---

## 2. Hardware & System Baseline

| Subsystem | Target choice |
| --- | --- |
| **MCU & Clock** | `STM32F746NGH6` @ **200–216 MHz** (`25 MHz` HSE + PLL), **I-Cache ON**, `PLLSAI` configured for `44.1 kHz` / `48 kHz` audio |
| **Audio Output** | Onboard **WM8994** codec (`SAI2` + `DMA2` circular ping-pong buffer, `I2C3` control) → green 3.5 mm headphone jack (`CN10`) |
| **Internal RAM** | Map all **320 KB** internal SRAM in IAR `.icf`: `DTCM` (`64 KB`, `0x20000000`), `SRAM1` (`240 KB`, `0x20010000`), `SRAM2` (`16 KB`, `0x2004C000`) |
| **Track Storage** | **Stage 2:** embedded `.mp3` byte array in `1 MB` internal Flash (`0x08000000`) · **Stage 3:** onboard microSD (`SDMMC1` + `FatFs`) |
| **Controls / Status** | Onboard user button (`PI11`) and LED (`PI1`) for Play/Pause/Next and status (expandable to LCD later) |
| **MP3 Decoder** | **Integer / fixed-point only** (e.g., fixed-point **Helix MP3** or **`minimp3`** with float/SIMD disabled) using static buffers (`HEAP = 0` or minimal) |

---

## 3. SY-RTOS Integration Contract (Must Preserve)

Import or reference the 3C kernel from `D:\repos\SY-RTOS\kernel`:
- `os.h`, `os.c`, `os_port_iar.s`
- Project-local `os_config.h` in the application include path

### Configuration (`os_config.h`)
- Set `OS_MAX_TASKS` (e.g., `4U`) and `OS_TASK_STACK_WORDS` (even `>= 16`, e.g., `2048U` = **8 KB/task**).
- Total static stack RAM is `(OS_MAX_TASKS + 1) * OS_TASK_STACK_WORDS * 4` bytes (includes the internal `idle` task stack).

### Hard Kernel & Cortex-M7 Invariants
1. **Integer-only task context (`FPU = None`):**
   `PendSV_Handler` saves only integer registers (`R4–R11` and `PSP`). Configure the IAR project with **`FPU = None`** and keep `SCB->CPACR` FPU bits disabled so tasks and decoders never touch `S0–S31` / `FPSCR`.
2. **Vector ownership (`SVC`, `PendSV`, `SysTick`):**
   `SY-RTOS` defines `SVC_Handler`, `PendSV_Handler`, and `SysTick_Handler` (1 kHz tick). Remove any duplicate handlers from CubeMX/HAL `stm32f7xx_it.c`.
3. **Clock & `os_init()` ordering:**
   - `os_init()` calls `SystemCoreClockUpdate()` to program `SysTick->LOAD` for 1 kHz, **disables interrupts (`PRIMASK = 1`)**, and stops `SysTick` until `os_start()`.
   - Run `SystemClock_Config()` **before** `os_init()`.
   - If using STM32 HAL/BSP (`HAL_Delay`), either use a hardware timer (`TIM6`) as the HAL timebase, **or** run blocking codec/SD initialization before `os_init()` / inside a task after `os_start()` (wiring `HAL_GetTick()` to `os_time_ms()`).
4. **Cortex-M7 D-Cache & DMA safety:**
   - Never call `SCB_DisableDCache()` after reset unless `(SCB->CCR & SCB_CCR_DC_Msk) != 0U` (cleaning uninitialized cache RAM faults).
   - For `SAI2` / `SDMMC1` DMA buffers: either keep **D-Cache disabled** initially (with **I-Cache enabled**), place DMA buffers in an MPU non-cacheable region (`SRAM2` / `DTCM`), or enforce 32-byte alignment with explicit `SCB_CleanDCache_by_Addr` / `SCB_InvalidateDCache_by_Addr`.
5. **Scheduling & API rules:**
   - Smaller priority number runs first (`0` = highest; `UINT32_MAX` reserved for `idle`).
   - Create all tasks before `os_start()`; tasks never return.
   - Blocking calls (`os_delay_ms`, `os_semaphore_take`, `os_mutex_lock`, `os_event_wait`) are **Task-only** and require `PRIMASK == 0`, `BASEPRI == 0`, and `FAULTMASK == 0`. Finite timeouts must be `<= OS_WAIT_MAX_MS` (`0x7FFFFFFFU`), or `OS_WAIT_FOREVER` (`UINT32_MAX`).
   - ISRs may call **only** `os_event_set_from_isr` and `os_semaphore_give_from_isr` (external IRQs or `SysTick`, **after** `os_start()`). Context switches happen via `PendSV` after ISR exit.

---

## 4. RTOS Task & Audio Pipeline Architecture

```text
[SD / Flash] ──► reader_task (prio 1) ──► [Bitstream Ring Buffer]
                                                   │
[SAI2 DMA ISR] ─(os_event_set_from_isr)─► decode_task (prio 0) ──► [PCM Ping / Pong DMA Buffer] ──► WM8994
                                                   ▲
[Button / UI]  ─► control_task (prio 2) ───────────┘ (Mutex / Event Flags: Play, Pause, Next)
```

- **`SAI2` DMA ISR:** Half-transfer sets `EVT_PING_EMPTY`; transfer-complete sets `EVT_PONG_EMPTY` via `os_event_set_from_isr`.
- **`decode_task` (Priority `0`):** Waits with `os_event_wait(..., EVT_PING_EMPTY | EVT_PONG_EMPTY, OS_EVENT_ANY, true, ...)`, decodes PCM samples into the free half-buffer (or fills silence when paused/underrun), and signals `reader_task` when bitstream space opens.
- **`reader_task` (Priority `1`, Stage 3):** Waits on a semaphore/event to refill the bitstream buffer from `FatFs`; shared playback/file state uses `OsMutex` (priority inheritance prevents audio starvation).
- **`control_task` (Priority `2`):** Debounces user input (play/pause/next) and updates status LEDs.

---

## 5. Staged Delivery Plan

### Stage 1 — Project Skeleton, 216 MHz Clock & Real-Time DMA Tone
- Set up IAR project (`FPU = None`), 320 KB SRAM `.icf`, 216 MHz PLL + `PLLSAI`, and `SY-RTOS` integration.
- Initialize `WM8994` + `SAI2` circular ping-pong DMA.
- Drive a clean `440 Hz` stereo test tone from `decode_task` woken by `os_event_set_from_isr`.
- **Done when:** IAR builds cleanly (`0` errors/warnings) and headphone output plays an uninterrupted tone with `idle` executing `WFI` between DMA half-transfers.

### Stage 2 — Internal-Flash MP3 Playback
- Integrate fixed-point MP3 decoder with static state and sized task stacks in `os_config.h`.
- Embed a short `44.1 kHz` stereo `.mp3` array in internal Flash and decode frames into the `SAI2` ping-pong buffer.
- **Done when:** Music plays cleanly at normal pitch/tempo with zero buffer underruns or faults.

### Stage 3 — microSD Streaming & Player Controls
- Add `SDMMC1` + `FatFs` and `reader_task` double/ring buffering.
- Add `control_task` for Play/Pause and Next Track across `.mp3` files on the SD card.
- **Done when:** Multiple tracks stream smoothly from microSD and respond cleanly to Play/Pause/Next without audio glitches.
