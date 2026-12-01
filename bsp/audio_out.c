#include "audio_out.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "board.h"
#include "player_config.h"
#include "stm32f7xx_hal.h"
#include "wm8994.h"
#include "control_bus.h"

#define CODEC_ADDRESS 0x34U
#define HALF_SAMPLES (PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS)
#define COPY_MARGIN_FRAMES 32U
#define REFILL_GUARD_FRAMES (PLAYER_PCM_FRAMES / 4U + COPY_MARGIN_FRAMES)

#if HALF_SAMPLES * 2U > UINT16_MAX
#error "The SAI DMA transfer count must fit its 16-bit API."
#endif

static SAI_HandleTypeDef sai;
static DMA_HandleTypeDef dma;
static AudioDmaState ownership;
static volatile AudioOutDiagnostics diagnostics;
static volatile uint32_t sequence;
static volatile uint32_t release_cycles;
static volatile bool running;
static volatile bool paused;
static uint32_t pause_cycles;
static uint32_t pause_interrupts;
static uint32_t codec_volume = 40U;
static AudioEqPreset codec_eq = AUDIO_EQ_FLAT;
static int8_t codec_custom_eq[AUDIO_EQ_BANDS];
static int8_t codec_balance;
static AudioOutputRoute codec_route = AUDIO_ROUTE_HEADPHONE;
static bool user_muted;
static bool sai_ready;
static bool codec_ready;
static bool codec_initialized;
static bool io_failed;
static bool primed;
static AudioOutNotify notification;
static void *notification_context;

#pragma location = ".dma"
#pragma data_alignment = 32
static int16_t samples[2][HALF_SAMPLES];

static AudioOutResult result(AudioOutResult value)
{
    diagnostics.last_result = value;
    return value;
}

static void bus_failure(void)
{
    ControlBusDiagnostics bus;
    control_bus_get_diagnostics(&bus);
    io_failed = true;
    diagnostics.i2c_status = bus.hal_status;
    diagnostics.i2c_error = bus.hal_error;
}

void AUDIO_IO_Init(void)
{
    if (!control_bus_init()) {
        bus_failure();
    }
}

void AUDIO_IO_DeInit(void)
{
    /* The touch controller shares the board-lifetime bus. */
}

void AUDIO_IO_Write(uint16_t address, uint16_t reg, uint16_t value)
{
    uint8_t bytes[2] = {(uint8_t)(value >> 8), (uint8_t)value};
    if (io_failed) {
        return;
    }
    if (!control_bus_write(address, reg, CONTROL_BUS_REG16, bytes, sizeof bytes)) {
        bus_failure();
    }
}

uint16_t AUDIO_IO_Read(uint16_t address, uint16_t reg)
{
    uint8_t bytes[2];
    if (io_failed) {
        return 0;
    }
    if (!control_bus_read(address, reg, CONTROL_BUS_REG16, bytes, sizeof bytes)) {
        bus_failure();
        return 0;
    }
    return (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
}

static void quiet_transfer(void)
{
    CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTEVAL);
    SET_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    CLEAR_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
    sai.Instance->IMR = 0;
    CLEAR_BIT(dma.Instance->CR, DMA_SxCR_EN | DMA_SxCR_HTIE | DMA_SxCR_TCIE |
                                 DMA_SxCR_TEIE | DMA_SxCR_DMEIE);
    CLEAR_BIT(dma.Instance->FCR, DMA_SxFCR_FEIE);
    running = false;
    paused = false;
}

static void silence_on_fault(uint32_t flags)
{
    if ((flags & AUDIO_OUT_ERROR_LATE) != 0 &&
        (diagnostics.error_flags & AUDIO_OUT_ERROR_LATE) == 0) {
        diagnostics.deadline_misses++;
    }
    if ((flags & AUDIO_OUT_ERROR_IO) != 0) {
        codec_initialized = false;
    }
    diagnostics.error_flags |= flags;
    quiet_transfer();
}

static AudioDmaSnapshot snapshot(void)
{
    AudioDmaSnapshot value = {0};
    uint32_t remaining;
    value.sequence = sequence;
    value.error_flags = diagnostics.error_flags;
    value.release_cycles = release_cycles;
    if (!running && !paused) {
        return value;
    }
    remaining = __HAL_DMA_GET_COUNTER(&dma);
    if (remaining == 0 || remaining > HALF_SAMPLES * 2U) {
        value.remaining_frames = 0;
        return value;
    }
    value.active_half = remaining > HALF_SAMPLES ? 0U : 1U;
    value.remaining_frames = (remaining > HALF_SAMPLES ?
                              remaining - HALF_SAMPLES : remaining) /
                              PLAYER_PCM_CHANNELS;
    if (__HAL_DMA_GET_FLAG(&dma, __HAL_DMA_GET_HT_FLAG_INDEX(&dma)) != 0 ||
        __HAL_DMA_GET_FLAG(&dma, __HAL_DMA_GET_TC_FLAG_INDEX(&dma)) != 0) {
        value.remaining_frames = 0;
    }
    return value;
}

AudioDmaSnapshot audio_out_progress(void)
{
    AudioDmaSnapshot value;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    value = snapshot();
    __set_PRIMASK(mask);
    return value;
}

static bool apply_codec_route(void)
{
    uint16_t r05 = 0x0303U;
    uint16_t r601 = 0x0001U;
    uint16_t r602 = 0x0001U;
    uint16_t r604 = 0x0000U;
    uint16_t r605 = 0x0000U;
    uint16_t r01 = 0x0303U;
    uint16_t r03 = 0x0030U;

    if (codec_route == AUDIO_ROUTE_SPEAKER) {
        r05 = 0x030CU;
        r601 = 0x0000U;
        r602 = 0x0000U;
        r604 = 0x0001U;
        r605 = 0x0001U;
        r01 = 0x3003U;
        r03 = 0x0300U;
    } else if (codec_route == AUDIO_ROUTE_BOTH) {
        r05 = 0x030FU;
        r601 = 0x0001U;
        r602 = 0x0001U;
        r604 = 0x0001U;
        r605 = 0x0001U;
        r01 = 0x3303U;
        r03 = 0x0330U;
    }
    AUDIO_IO_Write(CODEC_ADDRESS, 0x05U, r05);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x601U, r601);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x602U, r602);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x604U, r604);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x605U, r605);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x01U, r01);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x03U, r03);
    if (codec_route != AUDIO_ROUTE_SPEAKER) {
        AUDIO_IO_Write(CODEC_ADDRESS, 0x60U, 0x00EEU);
    }
    return !io_failed;
}

static bool apply_codec_eq(void)
{
    AudioEqRegisters regs;

    audio_eq_encode((uint8_t)codec_eq, codec_custom_eq, &regs);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x480U, regs.eq_gains_1);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x481U, regs.eq_gains_2);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x610U, regs.dac_volume);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x611U, regs.dac_volume);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x612U, regs.dac_volume);
    AUDIO_IO_Write(CODEC_ADDRESS, 0x613U, regs.dac_volume);
    return !io_failed;
}

static bool apply_codec_volume_and_mute(bool allow_unmute)
{
    if (codec_volume > 0U) {
        uint8_t converted = VOLUME_CONVERT(codec_volume);
        uint16_t left_pga;
        uint16_t right_pga;
        if (converted > 0x3EU) {
            converted = 0x3FU;
        }
        audio_eq_balance_pga(converted, codec_balance, &left_pga, &right_pga);
        AUDIO_IO_Write(CODEC_ADDRESS, 0x1CU, left_pga);
        AUDIO_IO_Write(CODEC_ADDRESS, 0x1DU, right_pga);
        AUDIO_IO_Write(CODEC_ADDRESS, 0x26U, left_pga);
        AUDIO_IO_Write(CODEC_ADDRESS, 0x27U, right_pga);
    }
    if (allow_unmute && !user_muted && codec_volume > 0U) {
        if (wm8994_SetMute(CODEC_ADDRESS, AUDIO_MUTE_OFF) != 0U) {
            return false;
        }
    } else {
        if (wm8994_SetMute(CODEC_ADDRESS, AUDIO_MUTE_ON) != 0U) {
            return false;
        }
    }
    return !io_failed;
}

static void handle_live_codec_io_error(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    codec_initialized = false;
    diagnostics.error_flags |= AUDIO_OUT_ERROR_IO;
    if (running || paused) {
        silence_on_fault(AUDIO_OUT_ERROR_IO);
    }
    __set_PRIMASK(mask);
}

AudioOutResult audio_out_init(uint32_t rate, AudioOutNotify notify, void *context)
{
    RCC_PeriphCLKInitTypeDef clocks;
    GPIO_InitTypeDef gpio = {0};
    if ((rate != 32000U && rate != 44100U && rate != 48000U) ||
        notify == NULL || running || paused) {
        return result(AUDIO_OUT_INVALID);
    }
    if (!board_dma_buffer_coherent(samples, sizeof samples)) {
        return result(AUDIO_OUT_INVALID);
    }
    if (sai_ready) {
        if (HAL_SAI_DeInit(&sai) != HAL_OK || HAL_DMA_DeInit(&dma) != HAL_OK) {
            return result(AUDIO_OUT_HW_ERROR);
        }
        sai_ready = false;
    }
    {
        AudioOutDiagnostics initial = {AUDIO_OUT_OK};
        diagnostics = initial;
    }
    sequence = 0;
    ownership.last_committed = 0;
    primed = false;
    codec_ready = false;
    io_failed = false;
    notification = notify;
    notification_context = context;
    diagnostics.sample_rate = rate;
    HAL_RCCEx_GetPeriphCLKConfig(&clocks);
    clocks.PeriphClockSelection = RCC_PERIPHCLK_SAI2;
    clocks.Sai2ClockSelection = RCC_SAI2CLKSOURCE_PLLI2S;
    clocks.PLLI2S.PLLI2SN = rate == 44100U ? 429U : 344U;
    clocks.PLLI2S.PLLI2SQ = rate == 44100U ? 2U : 7U;
    clocks.PLLI2SDivQ = rate == 44100U ? 19U : 1U;
    if (HAL_RCCEx_PeriphCLKConfig(&clocks) != HAL_OK) {
        return result(AUDIO_OUT_HW_ERROR);
    }
    __HAL_RCC_GPIOI_CLK_ENABLE();
    __HAL_RCC_SAI2_CLK_ENABLE();
    __HAL_RCC_DMA2_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF10_SAI2;
    HAL_GPIO_Init(GPIOI, &gpio);
    dma.Instance = DMA2_Stream4;
    dma.Init.Channel = DMA_CHANNEL_3;
    dma.Init.Direction = DMA_MEMORY_TO_PERIPH;
    dma.Init.PeriphInc = DMA_PINC_DISABLE;
    dma.Init.MemInc = DMA_MINC_ENABLE;
    dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD;
    dma.Init.MemDataAlignment = DMA_MDATAALIGN_HALFWORD;
    dma.Init.Mode = DMA_CIRCULAR;
    dma.Init.Priority = DMA_PRIORITY_VERY_HIGH;
    dma.Init.FIFOMode = DMA_FIFOMODE_ENABLE;
    dma.Init.FIFOThreshold = DMA_FIFO_THRESHOLD_FULL;
    dma.Init.MemBurst = DMA_MBURST_SINGLE;
    dma.Init.PeriphBurst = DMA_PBURST_SINGLE;
    if (HAL_DMA_Init(&dma) != HAL_OK) {
        diagnostics.hal_error = HAL_DMA_GetError(&dma);
        return result(AUDIO_OUT_HW_ERROR);
    }
    sai.Instance = SAI2_Block_A;
    sai.Init.AudioFrequency = rate;
    sai.Init.AudioMode = SAI_MODEMASTER_TX;
    sai.Init.NoDivider = SAI_MASTERDIVIDER_ENABLED;
    sai.Init.Protocol = SAI_FREE_PROTOCOL;
    sai.Init.DataSize = SAI_DATASIZE_16;
    sai.Init.FirstBit = SAI_FIRSTBIT_MSB;
    sai.Init.ClockStrobing = SAI_CLOCKSTROBING_RISINGEDGE;
    sai.Init.Synchro = SAI_ASYNCHRONOUS;
    sai.Init.OutputDrive = SAI_OUTPUTDRIVE_ENABLED;
    sai.Init.FIFOThreshold = SAI_FIFOTHRESHOLD_1QF;
    sai.Init.MonoStereoMode = SAI_STEREOMODE;
    sai.Init.CompandingMode = SAI_NOCOMPANDING;
    sai.Init.TriState = SAI_OUTPUT_NOTRELEASED;
    sai.FrameInit.FrameLength = 64;
    sai.FrameInit.ActiveFrameLength = 32;
    sai.FrameInit.FSDefinition = SAI_FS_CHANNEL_IDENTIFICATION;
    sai.FrameInit.FSPolarity = SAI_FS_ACTIVE_LOW;
    sai.FrameInit.FSOffset = SAI_FS_BEFOREFIRSTBIT;
    sai.SlotInit.SlotSize = SAI_SLOTSIZE_DATASIZE;
    sai.SlotInit.SlotNumber = 4;
    sai.SlotInit.SlotActive = SAI_SLOTACTIVE_0 | SAI_SLOTACTIVE_2;
    __HAL_LINKDMA(&sai, hdmatx, dma);
    if (HAL_SAI_Init(&sai) != HAL_OK) {
        diagnostics.hal_error = HAL_SAI_GetError(&sai);
        return result(AUDIO_OUT_HW_ERROR);
    }
    sai_ready = true;
    SET_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    __HAL_SAI_ENABLE(&sai);
    if (!codec_initialized) {
        if (wm8994_ReadID(CODEC_ADDRESS) != WM8994_ID || io_failed ||
            wm8994_Reset(CODEC_ADDRESS) != 0 ||
            wm8994_Init(CODEC_ADDRESS, OUTPUT_DEVICE_HEADPHONE, (uint8_t)codec_volume, rate) != 0 ||
            !apply_codec_route() ||
            !apply_codec_eq() ||
            !apply_codec_volume_and_mute(false) || io_failed) {
            diagnostics.error_flags |= AUDIO_OUT_ERROR_IO;
            return result(AUDIO_OUT_HW_ERROR);
        }
        codec_initialized = true;
    } else if (wm8994_ReadID(CODEC_ADDRESS) != WM8994_ID || io_failed ||
               wm8994_SetFrequency(CODEC_ADDRESS, rate) != 0 ||
               !apply_codec_route() ||
               !apply_codec_eq() ||
               !apply_codec_volume_and_mute(false) || io_failed) {
        codec_initialized = false;
        diagnostics.error_flags |= AUDIO_OUT_ERROR_IO;
        return result(AUDIO_OUT_HW_ERROR);
    }
    codec_ready = true;
    HAL_NVIC_SetPriority(DMA2_Stream4_IRQn, 4U, 0);
    HAL_NVIC_SetPriority(SAI2_IRQn, 4U, 0);
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream4_IRQn);
    HAL_NVIC_ClearPendingIRQ(SAI2_IRQn);
    HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
    HAL_NVIC_EnableIRQ(SAI2_IRQn);
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_prime(const int16_t *first, const int16_t *second,
                               size_t frames_per_half)
{
    if (!codec_ready || running || first == NULL || second == NULL ||
        frames_per_half != PLAYER_PCM_FRAMES) {
        return result(AUDIO_OUT_INVALID);
    }
    memcpy(samples[0], first, sizeof samples[0]);
    memcpy(samples[1], second, sizeof samples[1]);
    sequence = 0;
    ownership.last_committed = 0;
    primed = true;
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_reprime(const int16_t *first, const int16_t *second,
                                 size_t frames_per_half, bool resume_now)
{
    uint32_t mask;
    if (!sai_ready || !codec_ready || (!running && !paused) ||
        diagnostics.error_flags != 0 || first == NULL || second == NULL ||
        frames_per_half != PLAYER_PCM_FRAMES) {
        return result(AUDIO_OUT_INVALID);
    }
    mask = __get_PRIMASK();
    __disable_irq();
    CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTEVAL);
    SET_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    CLEAR_BIT(sai.Instance->IMR, SAI_IT_OVRUDR);
    CLEAR_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
    __DSB();
    running = false;
    paused = false;
    __set_PRIMASK(mask);

    HAL_NVIC_DisableIRQ(DMA2_Stream4_IRQn);
    HAL_NVIC_DisableIRQ(SAI2_IRQn);
    if (HAL_DMA_GetState(&dma) == HAL_DMA_STATE_BUSY &&
        HAL_SAI_DMAStop(&sai) != HAL_OK) {
        diagnostics.hal_error = HAL_SAI_GetError(&sai);
        silence_on_fault(AUDIO_OUT_ERROR_IO);
        HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
        HAL_NVIC_EnableIRQ(SAI2_IRQn);
        return result(AUDIO_OUT_HW_ERROR);
    }
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream4_IRQn);
    HAL_NVIC_ClearPendingIRQ(SAI2_IRQn);

    memcpy(samples[0], first, sizeof samples[0]);
    memcpy(samples[1], second, sizeof samples[1]);
    if ((sequence & 1U) != 0U) {
        sequence++;
    }
    ownership.last_committed = sequence;
    primed = true;
    __DMB();
    __HAL_SAI_CLEAR_FLAG(&sai, SAI_FLAG_OVRUDR);

    if (HAL_SAI_Transmit_DMA(&sai, (uint8_t *)samples,
                            (uint16_t)(HALF_SAMPLES * 2U)) != HAL_OK) {
        diagnostics.hal_error = HAL_SAI_GetError(&sai);
        silence_on_fault(AUDIO_OUT_ERROR_IO);
        HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
        HAL_NVIC_EnableIRQ(SAI2_IRQn);
        return result(AUDIO_OUT_HW_ERROR);
    }
    /* HAL_DMA_Start_IT unconditionally sets FEIE; mask non-fatal FIFO flags like SD_DMAError. */
    CLEAR_BIT(dma.Instance->FCR, DMA_SxFCR_FEIE);

    mask = __get_PRIMASK();
    __disable_irq();
    if (resume_now) {
        release_cycles = DWT->CYCCNT;
        paused = false;
        running = true;
        SET_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
        CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
        __DMB();
    } else {
        pause_cycles = DWT->CYCCNT;
        release_cycles = pause_cycles;
        pause_interrupts = sai.Instance->IMR;
        CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTEVAL);
        SET_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
        CLEAR_BIT(sai.Instance->IMR, SAI_IT_OVRUDR);
        CLEAR_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
        __DSB();
        paused = true;
        running = false;
    }
    __set_PRIMASK(mask);

    HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
    HAL_NVIC_EnableIRQ(SAI2_IRQn);
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_start(void)
{
    if (!primed || running || diagnostics.error_flags != 0) {
        return result(AUDIO_OUT_INVALID);
    }
    if ((!user_muted && codec_volume > 0U && wm8994_Play(CODEC_ADDRESS, NULL, 0) != 0) ||
        ((user_muted || codec_volume == 0U) && wm8994_SetMute(CODEC_ADDRESS, AUDIO_MUTE_ON) != 0) ||
        io_failed) {
        codec_initialized = false;
        diagnostics.error_flags |= AUDIO_OUT_ERROR_IO;
        return result(AUDIO_OUT_HW_ERROR);
    }
    __DMB();
    __HAL_SAI_CLEAR_FLAG(&sai, SAI_FLAG_OVRUDR);
    running = true;
    HAL_NVIC_DisableIRQ(DMA2_Stream4_IRQn);
    if (HAL_SAI_Transmit_DMA(&sai, (uint8_t *)samples,
                            (uint16_t)(HALF_SAMPLES * 2U)) != HAL_OK) {
        diagnostics.hal_error = HAL_SAI_GetError(&sai);
        silence_on_fault(AUDIO_OUT_ERROR_IO);
        HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
        return result(AUDIO_OUT_HW_ERROR);
    }
    /* HAL_DMA_Start_IT unconditionally sets FEIE; mask non-fatal FIFO flags like SD_DMAError. */
    CLEAR_BIT(dma.Instance->FCR, DMA_SxFCR_FEIE);
    HAL_NVIC_EnableIRQ(DMA2_Stream4_IRQn);
    CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_pause(void)
{
    uint32_t mask;
    if (!running || paused) {
        return result(AUDIO_OUT_INVALID);
    }
    mask = __get_PRIMASK();
    __disable_irq();
    pause_cycles = DWT->CYCCNT;
    pause_interrupts = sai.Instance->IMR;
    CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTEVAL);
    SET_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    CLEAR_BIT(sai.Instance->IMR, SAI_IT_OVRUDR);
    CLEAR_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
    __DSB();
    paused = true;
    running = false;
    __set_PRIMASK(mask);
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_resume(void)
{
    uint32_t mask;
    uint32_t now;
    uint32_t released_at;
    if (!paused || diagnostics.error_flags != 0) {
        return result(AUDIO_OUT_INVALID);
    }
    mask = __get_PRIMASK();
    __disable_irq();
    now = DWT->CYCCNT;
    released_at = release_cycles;
    release_cycles = released_at + (now - pause_cycles);
    __HAL_SAI_CLEAR_FLAG(&sai, SAI_FLAG_OVRUDR);
    sai.Instance->IMR = pause_interrupts;
    paused = false;
    running = true;
    SET_BIT(sai.Instance->CR1, SAI_xCR1_DMAEN);
    CLEAR_BIT(sai.Instance->CR2, SAI_xCR2_MUTE);
    __DMB();
    __set_PRIMASK(mask);
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_volume(uint32_t volume)
{
    if (volume > 100U) {
        return result(AUDIO_OUT_INVALID);
    }
    codec_volume = volume;
    if (codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_volume_and_mute(running || paused)) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_set_eq(AudioEqPreset preset)
{
    if ((unsigned int)preset > (unsigned int)AUDIO_EQ_CUSTOM) {
        return result(AUDIO_OUT_INVALID);
    }
    codec_eq = preset;
    if (codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_eq()) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_set_custom_eq(const int8_t bands[AUDIO_EQ_BANDS])
{
    if (!audio_eq_bands_valid(bands)) {
        return result(AUDIO_OUT_INVALID);
    }
    memcpy(codec_custom_eq, bands, sizeof codec_custom_eq);
    if (codec_eq == AUDIO_EQ_CUSTOM && codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_eq()) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_set_balance(int8_t balance_db)
{
    if (!audio_eq_balance_valid(balance_db)) {
        return result(AUDIO_OUT_INVALID);
    }
    codec_balance = balance_db;
    if (codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_volume_and_mute(running || paused)) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_set_route(AudioOutputRoute route)
{
    if ((unsigned int)route > (unsigned int)AUDIO_ROUTE_BOTH) {
        return result(AUDIO_OUT_INVALID);
    }
    codec_route = route;
    if (codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_route()) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioOutResult audio_out_set_mute(bool muted)
{
    user_muted = muted;
    if (codec_ready && codec_initialized) {
        io_failed = false;
        if (!apply_codec_volume_and_mute(running || paused)) {
            handle_live_codec_io_error();
            return result(AUDIO_OUT_HW_ERROR);
        }
    }
    return result(AUDIO_OUT_OK);
}

AudioEqPreset audio_out_get_eq(void)
{
    return codec_eq;
}

int8_t audio_out_get_balance(void)
{
    return codec_balance;
}

AudioOutputRoute audio_out_get_route(void)
{
    return codec_route;
}

bool audio_out_is_muted(void)
{
    return user_muted;
}

AudioOutResult audio_out_refill(uint32_t expected, const int16_t *pcm, size_t frames)
{
    AudioDmaSnapshot value;
    AudioDmaDecision decision;
    uint32_t mask;
    uint32_t start;
    uint32_t end;
    uint32_t latency;
    uint8_t half;
    if (!running || pcm == NULL || frames != PLAYER_PCM_FRAMES) {
        return result((diagnostics.error_flags & AUDIO_OUT_ERROR_LATE) != 0 ?
                      AUDIO_OUT_LATE : (diagnostics.error_flags != 0 ?
                                       AUDIO_OUT_HW_ERROR : AUDIO_OUT_INVALID));
    }
    mask = __get_PRIMASK();
    __disable_irq();
    value = snapshot();
    decision = audio_dma_claim(&ownership, &value, REFILL_GUARD_FRAMES, &half);
    if (decision != AUDIO_DMA_WRITABLE || value.sequence != expected) {
        silence_on_fault(AUDIO_OUT_ERROR_LATE);
        __set_PRIMASK(mask);
        return result(AUDIO_OUT_LATE);
    }
    start = DWT->CYCCNT;
    memcpy(samples[half], pcm, sizeof samples[half]);
    __DMB();
    end = DWT->CYCCNT;
    latency = end - value.release_cycles;
    if (end - start > diagnostics.max_copy_cycles) {
        diagnostics.max_copy_cycles = end - start;
    }
    if (latency > diagnostics.max_refill_cycles) {
        diagnostics.max_refill_cycles = latency;
    }
    if ((uint64_t)(end - start) * diagnostics.sample_rate >
        (uint64_t)COPY_MARGIN_FRAMES * SystemCoreClock ||
        (uint64_t)latency * diagnostics.sample_rate * 4U >
        (uint64_t)PLAYER_PCM_FRAMES * SystemCoreClock * 3U) {
        silence_on_fault(AUDIO_OUT_ERROR_LATE);
        __set_PRIMASK(mask);
        return result(AUDIO_OUT_LATE);
    }
    audio_dma_commit(&ownership, expected);
    __set_PRIMASK(mask);
    return result(AUDIO_OUT_OK);
}

static void released(SAI_HandleTypeDef *handle, uint8_t half)
{
    AudioDmaSnapshot value;
    uint32_t now;
    uint32_t rate;
    uint8_t writable;
    if (handle != &sai || (!running && !paused)) {
        diagnostics.unexpected_irqs++;
        return;
    }
    sequence++;
    if (paused) {
        release_cycles = pause_cycles;
        diagnostics.completed_frames += PLAYER_PCM_FRAMES;
        notification(notification_context);
        return;
    }
    value = snapshot();
    now = DWT->CYCCNT;
    rate = diagnostics.sample_rate;
    release_cycles = now -
        (uint32_t)(((uint64_t)(PLAYER_PCM_FRAMES - value.remaining_frames + 1U) *
                    SystemCoreClock + rate - 1U) / rate);
    value.release_cycles = release_cycles;
    diagnostics.completed_frames += PLAYER_PCM_FRAMES;
    if (half != (uint8_t)((sequence - 1U) & 1U) ||
        audio_dma_claim(&ownership, &value, REFILL_GUARD_FRAMES, &writable) != AUDIO_DMA_WRITABLE) {
        silence_on_fault(AUDIO_OUT_ERROR_LATE);
    }
    notification(notification_context);
}

void HAL_SAI_TxHalfCpltCallback(SAI_HandleTypeDef *handle)
{
    released(handle, 0);
}

void HAL_SAI_TxCpltCallback(SAI_HandleTypeDef *handle)
{
    released(handle, 1);
}

void HAL_SAI_ErrorCallback(SAI_HandleTypeDef *handle)
{
    if (handle == &sai && (running || paused)) {
        uint32_t sai_error = HAL_SAI_GetError(handle);
        if (sai_error == HAL_SAI_ERROR_DMA && HAL_DMA_GetError(&dma) == HAL_DMA_ERROR_FE) {
            dma.ErrorCode = HAL_DMA_ERROR_NONE;
            handle->ErrorCode = HAL_SAI_ERROR_NONE;
            return;
        }
        diagnostics.hal_error = sai_error;
        silence_on_fault(diagnostics.hal_error | AUDIO_OUT_ERROR_IO);
        notification(notification_context);
    } else {
        diagnostics.unexpected_irqs++;
    }
}

AudioOutResult audio_out_stop(void)
{
    bool failed = false;
    if (sai_ready) {
        uint32_t mask = __get_PRIMASK();
        __disable_irq();
        quiet_transfer();
        __set_PRIMASK(mask);
    }
    if (codec_ready) {
        io_failed = false;
        failed = wm8994_SetMute(CODEC_ADDRESS, AUDIO_MUTE_ON) != 0 || io_failed;
        if (failed) {
            codec_initialized = false;
        }
    }
    if (sai_ready) {
        if (HAL_DMA_GetState(&dma) == HAL_DMA_STATE_BUSY &&
            HAL_SAI_DMAStop(&sai) != HAL_OK) {
            diagnostics.hal_error = HAL_SAI_GetError(&sai);
            failed = true;
        }
        __HAL_SAI_DISABLE(&sai);
    }
    primed = false;
    return result(failed ? AUDIO_OUT_HW_ERROR : AUDIO_OUT_OK);
}

void audio_out_emergency_stop(void)
{
    codec_initialized = false;
    if (sai_ready) {
        uint32_t mask = __get_PRIMASK();
        __disable_irq();
        quiet_transfer();
        primed = false;
        __set_PRIMASK(mask);
    }
}

void audio_out_get_diagnostics(AudioOutDiagnostics *out)
{
    uint32_t mask;
    assert(out != NULL);
    mask = __get_PRIMASK();
    __disable_irq();
    *out = diagnostics;
    __set_PRIMASK(mask);
}

void audio_out_dma_irq(void)
{
    if (sai_ready) {
        HAL_DMA_IRQHandler(&dma);
    }
}

void audio_out_sai_irq(void)
{
    if (sai_ready) {
        HAL_SAI_IRQHandler(&sai);
    }
}
