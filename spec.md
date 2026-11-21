# STM32 MP3 Player — Requirements & Software Architecture

**Document type:** Software Requirements & Architecture  
**Status:** Superseded planning input - see the [approved design](docs/superpowers/specs/2026-11-20-sy-rtos-mp3-player-design.md)  
**Target platform:** STM32 MCU  
**RTOS interface:** CMSIS-RTOS2  
**Hardware abstraction:** STM32 HAL / LL

This document is retained for historical context, not as the active delivery
contract. The approved design and [Phase 1 plan](docs/superpowers/plans/2026-11-20-sd-mp3-playback.md)
govern the STM32F746G-DISCO target, native SY-RTOS integration, GitHub dependency
policy, and SD-card-first playback milestone.

---

## 1. Project Overview

### 1.1 Objective

Develop an embedded music player application on an STM32 microcontroller, using an RTOS to manage concurrent application activities.

The project has two objectives:

1. Deliver a functional MP3 player with audio playback, file management, and a graphical user interface.
2. Establish a modular software architecture that separates application logic, RTOS services, middleware, and hardware drivers.

The software should not be tightly coupled to a particular RTOS implementation. It should be possible to replace the underlying RTOS without requiring substantial changes to application code.

### 1.2 Development Philosophy

The project follows these principles:

- Keep the RTOS kernel independent of peripheral hardware.
- Use CMSIS-RTOS2 as the common RTOS API.
- Use STM32 HAL/LL for MCU peripheral access.
- Keep application logic independent of the underlying RTOS implementation.
- Prefer established middleware and libraries over implementing everything from scratch.
- Introduce synchronization and concurrency only where required.
- Keep hardware drivers reusable across different RTOS implementations.

---

## 2. Functional Requirements

### 2.1 Audio Playback

The player shall support:

- MP3 audio playback from an external SD card.
- WAV audio playback.
- Audio output through the board's audio interface.
- DMA-based audio transmission where supported by the hardware.
- Continuous playback using buffered audio data.
- Playback control, including play, pause, resume, and stop.

The audio pipeline is expected to contain:

1. Read encoded audio data from storage.
2. Decode MP3 or process WAV data.
3. Prepare PCM audio buffers.
4. Transfer PCM data to the audio peripheral through DMA.
5. Refill buffers as playback progresses.

### 2.2 Graphical User Interface

The player shall provide a graphical interface supporting:

- Album artwork display.
- Lyrics display.
- Playback status and controls.
- Touch input.
- Basic navigation and music selection.

LVGL is a candidate GUI framework.

### 2.3 Storage and File Management

The player shall support:

- Reading music files from an external SD card.
- Accessing supported audio formats through a filesystem.
- Reading album artwork and other associated metadata.
- Loading fonts and other UI resources from external flash where appropriate.

FatFs is the candidate filesystem middleware.

### 2.4 Resource Management

The application shall manage:

- Audio buffers.
- File handles and filesystem access.
- GUI resources.
- Decoder state.
- Task stacks and synchronization objects.

Large buffers should preferably be statically allocated or allocated from controlled memory regions to improve predictability.

---

## 3. Target Software Architecture

### 3.1 Layered Architecture

The software shall follow a layered architecture:

```text
+--------------------------------------------+
|              Application Layer             |
|                                            |
| Audio Playback | UI | Storage | Controller|
+--------------------------------------------+
                      |
                      v
+--------------------------------------------+
|           CMSIS-RTOS2 / OSAL Layer          |
|                                            |
| Thread | Mutex | Semaphore | Queue | Timer |
+--------------------------------------------+
                      |
                      v
+--------------------------------------------+
|            Middleware / Libraries          |
|                                            |
| FatFs | LVGL | MP3 Decoder | WAV Handler   |
+--------------------------------------------+
                      |
                      v
+--------------------------------------------+
|       BSP / Peripheral Driver Layer        |
|                                            |
| Audio | SD Card | Display | Touch | Flash  |
+--------------------------------------------+
                      |
                      v
+--------------------------------------------+
|            STM32 HAL / LL Layer             |
|                                            |
| GPIO | DMA | I2S | SPI | SDIO | I2C | etc. |
+--------------------------------------------+
                      |
                      v
+--------------------------------------------+
|               STM32 Hardware              |
+--------------------------------------------+
```

The diagram describes logical dependencies. Individual middleware components may interact with drivers through different interfaces depending on their integration requirements.

### 3.2 Application Layer

The application layer contains the actual music-player functionality.

It shall not directly depend on native RTOS APIs such as:

- FreeRTOS `xTaskCreate()`
- FreeRTOS `xSemaphoreTake()`
- RT-Thread `rt_thread_create()`
- RT-Thread `rt_sem_take()`

Instead, application code shall use CMSIS-RTOS2 APIs or a project-defined OSAL interface built on top of CMSIS-RTOS2.

### 3.3 RTOS Abstraction Layer

CMSIS-RTOS2 shall provide the common interface between the application and the underlying RTOS kernel.

Required services include:

| Service | Purpose |
|---|---|
| Thread | Execute concurrent application activities |
| Mutex | Protect shared resources |
| Semaphore | Signal events and synchronize activities |
| Message Queue | Exchange data and commands |
| Timer | Execute periodic or delayed operations |
| Delay | Suspend a thread for a specified period |
| Thread Flags | Lightweight task event signaling, if needed |

The application shall use these standardized interfaces instead of kernel-specific APIs.

The underlying kernel can then be replaced by another compatible implementation, provided the required CMSIS-RTOS2 functionality and behavior are supported.

### 3.4 Peripheral Driver Layer

Peripheral drivers shall encapsulate access to MCU peripherals.

Examples include:

- Audio output driver.
- SD card driver.
- Display driver.
- Touch input driver.
- External flash driver.

Drivers should expose application-friendly interfaces rather than requiring application code to manipulate HAL handles directly.

Where practical, low-level drivers should remain independent of the RTOS.

For example, an I2S audio driver should be able to start a DMA transfer and report its completion through a callback. A higher-level component can then translate that event into an RTOS semaphore or queue notification.

### 3.5 Hardware Abstraction Layer

STM32 HAL/LL shall provide the underlying peripheral access.

Examples:

- `HAL_I2S_Transmit_DMA()`
- `HAL_SPI_TransmitReceive()`
- `HAL_SD_ReadBlocks_DMA()`
- GPIO and DMA operations.

HAL/LL is generally RTOS-independent. The same peripheral implementation can be reused with different RTOS kernels, provided the MCU, peripheral configuration, and driver integration remain compatible.

---

## 4. RTOS Portability Requirements

### 4.1 Primary Requirement

The application shall be independent of the underlying RTOS kernel implementation.

The project should be able to switch between:

- The project's educational RTOS.
- FreeRTOS.
- RT-Thread.
- Other RTOS implementations that provide a suitable CMSIS-RTOS2 interface.

The application should not require source-code changes when switching between compatible implementations.

### 4.2 CMSIS-RTOS2 Compatibility

CMSIS-RTOS2 shall serve as the standardized RTOS interface.

Examples:

| Operation | CMSIS-RTOS2 API |
|---|---|
| Create thread | `osThreadNew()` |
| Delay thread | `osDelay()` |
| Create mutex | `osMutexNew()` |
| Acquire mutex | `osMutexAcquire()` |
| Release mutex | `osMutexRelease()` |
| Create semaphore | `osSemaphoreNew()` |
| Acquire semaphore | `osSemaphoreAcquire()` |
| Release semaphore | `osSemaphoreRelease()` |
| Create queue | `osMessageQueueNew()` |
| Send message | `osMessageQueuePut()` |
| Receive message | `osMessageQueueGet()` |

### 4.3 Portability Limitations

CMSIS-RTOS2 compatibility does not guarantee identical behavior across all kernels.

The following shall be validated when changing the underlying RTOS:

- Priority mapping and scheduling behavior.
- Mutex priority inheritance.
- Timeout and tick resolution.
- ISR-safe API availability and restrictions.
- Memory allocation behavior.
- Thread stack configuration.
- Timer behavior.
- Kernel configuration and initialization.

Application code shall avoid depending on implementation-specific behavior unless explicitly documented.

---

## 5. Middleware and Third-Party Library Requirements

Third-party components do not all require RTOS support.

They can be classified into three categories.

### 5.1 RTOS-Independent Libraries

These libraries perform software processing and do not need to know which RTOS is running.

Examples:

| Library | Responsibility |
|---|---|
| MP3 decoder | Decode compressed audio |
| WAV processing | Parse and process WAV data |
| Image decoder | Decode album artwork |
| Font renderer | Render text and fonts |

These libraries can generally remain unchanged when the RTOS changes.

However, their mutable internal state must not be accessed concurrently without appropriate synchronization. Separate decoding streams should have independent decoder state.

### 5.2 Libraries with Optional RTOS Integration

These libraries can operate without an RTOS but provide mechanisms for multithreaded environments.

**FatFs**

- Supports bare-metal and RTOS-based applications.
- Can enable reentrant filesystem operations through `FF_FS_REENTRANT`.
- Requires appropriate synchronization hooks when reentrancy is enabled.
- The underlying disk I/O driver must also be safe for the intended access pattern.

A simpler initial design is to centralize filesystem operations in one storage task and let other tasks submit requests through a message queue.

**LVGL**

- Can operate in bare-metal or RTOS-based systems.
- Requires periodic execution of `lv_timer_handler()`.
- Needs appropriate tick updates.
- Requires synchronization if multiple threads access LVGL APIs concurrently.

The preferred design is to let one UI task own LVGL operations. Other tasks send UI update requests through a message queue.

### 5.3 RTOS-Integrated Components

Some middleware or libraries depend directly on an RTOS API.

These components may require:

- A CMSIS-RTOS2 implementation.
- An OSAL adapter.
- A kernel-specific porting layer.

When choosing third-party libraries, prefer components that support a standard OS interface or allow an RTOS-independent configuration.

---

## 6. Proposed Application Task Architecture

The following is an initial task decomposition, not a fixed requirement. It should be refined after measuring actual execution time, memory use, and audio deadlines.

### 6.1 UI Task

Responsibilities:

- Execute LVGL processing.
- Update playback status.
- Display album artwork and lyrics.
- Handle touch input.
- Receive UI update messages from other tasks.

Suggested priority: Medium.

### 6.2 Audio Task

Responsibilities:

- Manage audio playback state.
- Obtain decoded audio data.
- Prepare PCM buffers.
- Coordinate DMA-based audio transmission.
- Refill audio buffers.

Suggested priority: High, subject to actual timing measurements.

The audio task should avoid long blocking operations, especially filesystem reads and image processing.

### 6.3 Storage Task

Responsibilities:

- Manage FatFs operations.
- Read audio files from the SD card.
- Load artwork and metadata.
- Respond to storage requests from other tasks.

Suggested priority: Medium or lower, depending on buffering requirements.

### 6.4 Background Processing Task

Potential responsibilities:

- Decode album artwork.
- Process metadata.
- Load fonts or other non-urgent resources.
- Perform non-time-critical operations.

Suggested priority: Low.

This task may be merged into another task if the application does not require independent background processing.

---

## 7. Inter-Task Communication and Synchronization

The application shall use RTOS synchronization mechanisms to coordinate concurrent activities.

### 7.1 Semaphores

Potential uses:

- Signal DMA transfer completion.
- Notify the audio task that a buffer is available.
- Signal completion of asynchronous peripheral operations.

### 7.2 Mutexes

Potential uses:

- Protect shared filesystem access when multiple tasks need it.
- Protect shared driver resources.
- Protect shared data structures.

Mutexes should not be used as a replacement for message passing where ownership transfer or asynchronous communication is more appropriate.

### 7.3 Message Queues

Potential uses:

- Send playback commands to the audio task.
- Send storage requests to the storage task.
- Notify the UI task about playback-state changes.
- Transfer buffer descriptors between processing stages.

Large audio buffers should generally not be copied through queues. Prefer passing pointers or buffer descriptors with a clearly defined ownership and lifetime model.

### 7.4 Interrupt Handling

Interrupt service routines shall remain short.

For example, a DMA completion interrupt should:

1. Acknowledge or process the hardware completion event.
2. Notify the relevant task using an ISR-safe RTOS operation.
3. Return promptly.

Long-running processing, filesystem operations, and GUI updates shall not be performed inside interrupt handlers.

---

## 8. Hardware and Middleware Portability

### 8.1 Peripheral Driver Portability

Peripheral drivers should depend on the STM32 hardware abstraction layer, not on a particular RTOS.

For example:

```text
Audio Application
       |
       v
Audio Driver Interface
       |
       v
STM32 HAL I2S / DMA
       |
       v
STM32 Audio Hardware
```

Changing FreeRTOS to RT-Thread should not require rewriting the HAL-based I2S or DMA implementation.

However, RTOS-dependent synchronization inside a driver must be isolated behind an abstraction interface.

### 8.2 Driver Design Guidelines

- Keep hardware initialization separate from RTOS initialization.
- Keep peripheral access separate from application logic.
- Prefer callback-based asynchronous driver interfaces.
- Avoid direct calls to FreeRTOS or RT-Thread APIs in low-level drivers.
- Handle interrupt-to-thread communication through an appropriate OS interface.
- Document peripheral ownership and concurrent-access restrictions.

---

## 9. Memory and Resource Requirements

The application shall account for the following memory resources:

| Resource | Purpose |
|---|---|
| Task stacks | Execution context for each application task |
| Audio buffers | Temporary PCM and compressed audio data |
| Decoder state | MP3 decoder context |
| Filesystem buffers | SD card and filesystem operations |
| GUI buffers | Display rendering and image processing |
| Message queues | Inter-task communication |
| Driver state | Peripheral configuration and transfer state |

The design should favor predictable memory usage.

Initial implementation should prefer static allocation for critical task stacks, synchronization objects, and audio buffers where practical.

Dynamic allocation may be used for non-critical resources if allocation failure is handled safely.

---

## 10. Non-Functional Requirements

### 10.1 Reliability

- Audio playback should not be interrupted by ordinary UI or background operations.
- Buffer management must prevent underruns during normal operation.
- Filesystem access must be synchronized correctly.
- Peripheral errors and storage failures must be handled gracefully.
- Shared resources must have clearly defined ownership.

### 10.2 Real-Time Behavior

- Audio processing must meet its playback deadlines.
- Interrupt handlers must execute quickly.
- Storage operations must not indefinitely block audio processing.
- Task priorities should reflect actual timing requirements.
- Scheduling behavior must be validated under realistic workloads.

### 10.3 Maintainability

- Application logic should be independent of the underlying RTOS.
- Peripheral drivers should be separated from application functionality.
- Middleware integration should be isolated.
- RTOS-specific code should be restricted to the RTOS adapter or porting layer.

### 10.4 Portability

The architecture should support:

1. Changing the RTOS kernel without rewriting application logic.
2. Reusing STM32 HAL/LL peripheral drivers across RTOS implementations.
3. Reusing RTOS-independent middleware.
4. Replacing middleware implementations without redesigning the entire application, where compatible interfaces exist.

---

## 11. Initial Technology Selection

| Layer | Candidate | Notes |
|---|---|---|
| MCU | STM32F469I | Existing MCU development target |
| RTOS interface | CMSIS-RTOS2 | Standardized API |
| RTOS kernel | Educational RTOS / FreeRTOS / RT-Thread | Replaceable implementation |
| Hardware abstraction | STM32 HAL / LL | MCU peripheral access |
| Filesystem | FatFs | SD card filesystem |
| GUI | LVGL | Display and touch UI |
| MP3 decoder | Helix MP3 or equivalent | RTOS-independent decoder candidate |
| Audio output | STM32 I2S + DMA | Subject to board audio hardware |
| Storage | External SD card | Music and media resources |
| Font/resource storage | External NOR flash | Existing hardware capability |

These are candidate technologies and should be verified against the exact MCU, board configuration, middleware versions, and available porting packages before implementation.

---

## 12. Implementation Roadmap

### Phase 1 — Establish the Software Architecture

- Define the project directory structure.
- Separate application, OS interface, middleware, BSP, and HAL.
- Define the initial OSAL/CMSIS-RTOS2 interface.
- Identify which drivers must remain RTOS-independent.

### Phase 2 — Integrate the RTOS

- Complete the required task and scheduling features.
- Implement synchronization primitives.
- Implement message queues.
- Provide the required CMSIS-RTOS2 API subset.
- Validate task and ISR interactions.

### Phase 3 — Integrate Peripheral Drivers

- Initialize audio hardware.
- Implement I2S and DMA operations.
- Integrate SD card access.
- Integrate display and touch input.
- Verify peripheral operation independently of the application.

### Phase 4 — Integrate Middleware

- Integrate FatFs.
- Integrate the MP3 decoder.
- Integrate LVGL.
- Establish synchronization and ownership rules.
- Validate each component independently.

### Phase 5 — Implement Application Features

- Implement audio playback.
- Implement buffering and DMA coordination.
- Implement UI and touch interactions.
- Implement album artwork and lyrics.
- Integrate storage and playback control.

### Phase 6 — Validate Portability

- Build and run the application with the educational RTOS.
- Integrate a second RTOS implementation through CMSIS-RTOS2.
- Compare behavior and timing.
- Identify any kernel-specific dependencies.
- Verify that application source code remains unchanged wherever possible.

---

## 13. Open Questions and Decisions

The following items need further investigation before the architecture can be finalized:

1. **Exact audio hardware configuration:** I2S interface, codec, sample rates, bit depths, and supported channels.
2. **Audio buffering strategy:** Buffer count, size, ownership, and DMA double-buffering or circular-buffer approach.
3. **SD card interface:** SDIO/SDMMC versus SPI, and the corresponding driver implementation.
4. **Display configuration:** Resolution, color format, framebuffer strategy, and LVGL version.
5. **Memory allocation:** Available internal SRAM, external RAM if present, and placement of large buffers.
6. **CMSIS-RTOS2 coverage:** Which APIs must be implemented by the educational RTOS.
7. **FatFs synchronization:** Single storage-task ownership versus multiple-task reentrant access.
8. **Error handling:** Recovery strategy for SD card removal, DMA errors, decoder errors, and memory allocation failures.
9. **Power management:** Whether low-power or idle-state optimization is required.

---

## 14. Final Architectural Principle

The project shall maintain three distinct portability boundaries:

**RTOS portability**

CMSIS-RTOS2 separates application and middleware synchronization code from the underlying RTOS kernel.

**Hardware portability across RTOS choices**

STM32 HAL/LL and RTOS-independent peripheral drivers separate hardware access from kernel implementation.

**Middleware portability**

Well-defined interfaces and isolated adapters allow libraries such as FatFs, LVGL, and audio decoders to operate without unnecessary coupling to the RTOS.

The intended result is an application architecture in which the RTOS is an interchangeable execution and synchronization service, rather than a fundamental dependency embedded throughout the application.

The goal is not to make every component universally portable. It is to make dependencies explicit, isolate unavoidable platform-specific code, and minimize the changes required when replacing one implementation with another.