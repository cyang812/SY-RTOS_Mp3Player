#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_out.h"
#include "board.h"
#include "control_bus.h"
#include "os.h"
#include "player_config.h"
#include "stm32f7xx_hal.h"
#include "wm8994.h"

TestCoreControl test_core;
TestCoreTrace test_dwt;
SAI_Block_TypeDef test_audio_sai;
DMA_Stream_TypeDef test_audio_dma;
GPIO_TypeDef test_audio_gpio;
uint32_t test_primask, test_ipsr, test_basepri, test_faultmask;
uint32_t SystemCoreClock = 216000000U;

static uint16_t codec_registers[0x900];
static bool expected_muted;
static bool fail_mute;
static bool dma_buffer_coherent = true;
static uint32_t coherency_checks;
static uint32_t dma_starts;
static uint32_t sai_deinits;
static uint32_t i2c_writes;
static uint32_t codec_resets;
static uint32_t codec_delay_ms_total;
static uint32_t notifications;
static bool allow_notifications;
static uint32_t last_plli2s_n;
static uint32_t last_plli2s_q;
static uint32_t last_plli2s_divq;
static SAI_HandleTypeDef *active_sai_handle;
static DMA_HandleTypeDef *active_dma_handle;
static const int16_t *last_dma_samples;
static const int16_t pcm[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS] = {0};

bool board_dma_buffer_coherent(const void *buffer, size_t size)
{
    assert(buffer != NULL &&
           size == PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * 2U * sizeof(int16_t));
    coherency_checks++;
    return dma_buffer_coherent;
}

bool control_bus_init(void)
{
    return true;
}

bool control_bus_read(uint16_t address, uint16_t reg, ControlBusRegister width,
                      uint8_t *data, uint16_t count)
{
    uint16_t value;
    assert(address == 0x34 && width == CONTROL_BUS_REG16 && count == 2);
    assert(reg < sizeof codec_registers / sizeof codec_registers[0]);
    value = reg == WM8994_CHIPID_ADDR ? WM8994_ID : codec_registers[reg];
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
    return true;
}

bool control_bus_write(uint16_t address, uint16_t reg, ControlBusRegister width,
                       uint8_t *data, uint16_t count)
{
    uint16_t value;
    assert(address == 0x34 && width == CONTROL_BUS_REG16 && count == 2);
    assert(reg < sizeof codec_registers / sizeof codec_registers[0]);
    value = (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
    i2c_writes++;
    if (fail_mute && reg == 0x420 && value == 0x0200) {
        return false;
    }
    if (reg == 0) {
        codec_resets++;
        memset(codec_registers, 0, sizeof codec_registers);
    } else {
        codec_registers[reg] = value;
    }
    return true;
}

void control_bus_get_diagnostics(ControlBusDiagnostics *out)
{
    ControlBusDiagnostics fault = {CONTROL_BUS_IO, 1U, HAL_TIMEOUT, 5U, 0U};
    *out = fault;
}

void os_delay_ms(uint32_t delay)
{
    codec_delay_ms_total += delay;
}

void board_fail_stop(uint32_t code)
{
    (void)code;
    assert(!"Codec startup entered an invalid context");
    abort();
}

void HAL_RCCEx_GetPeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    memset(clocks, 0, sizeof *clocks);
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    assert(clocks->PeriphClockSelection == RCC_PERIPHCLK_SAI2);
    last_plli2s_n = clocks->PLLI2S.PLLI2SN;
    last_plli2s_q = clocks->PLLI2S.PLLI2SQ;
    last_plli2s_divq = clocks->PLLI2SDivQ;
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *pins)
{
    assert(port == GPIOI && pins->Alternate == GPIO_AF10_SAI2);
}

HAL_StatusTypeDef HAL_DMA_Init(DMA_HandleTypeDef *handle)
{
    assert(handle->Instance == DMA2_Stream4);
    assert(handle->Init.FIFOMode == DMA_FIFOMODE_ENABLE);
    assert(handle->Init.FIFOThreshold == DMA_FIFO_THRESHOLD_FULL);
    active_dma_handle = handle;
    handle->State = HAL_DMA_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA_DeInit(DMA_HandleTypeDef *handle)
{
    handle->State = HAL_DMA_STATE_RESET;
    return HAL_OK;
}

HAL_DMA_StateTypeDef HAL_DMA_GetState(DMA_HandleTypeDef *handle)
{
    return handle->State;
}

uint32_t HAL_DMA_GetError(DMA_HandleTypeDef *handle)
{
    return handle->ErrorCode;
}

HAL_StatusTypeDef HAL_SAI_Init(SAI_HandleTypeDef *handle)
{
    assert(handle->Instance == SAI2_Block_A && handle->hdmatx != NULL);
    active_sai_handle = handle;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_SAI_DeInit(SAI_HandleTypeDef *handle)
{
    assert(handle->Instance == SAI2_Block_A);
    sai_deinits++;
    return HAL_OK;
}

uint32_t HAL_SAI_GetError(const SAI_HandleTypeDef *handle)
{
    return handle->ErrorCode;
}

HAL_StatusTypeDef HAL_SAI_Transmit_DMA(SAI_HandleTypeDef *handle, uint8_t *data,
                                     uint16_t size)
{
    assert(data != NULL && size == PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * 2U);
    assert(((codec_registers[0x420] & 0x0200U) != 0U) == expected_muted);
    assert(((codec_registers[0x422] & 0x0200U) != 0U) == expected_muted);
    dma_starts++;
    last_dma_samples = (const int16_t *)data;
    handle->hdmatx->State = HAL_DMA_STATE_BUSY;
    handle->hdmatx->Instance->NDTR = size;
    /* Simulate STM32CubeF7 HAL_DMA_Start_IT unconditionally setting DMA_IT_FE. */
    handle->hdmatx->Instance->FCR |= DMA_SxFCR_FEIE;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_SAI_DMAStop(SAI_HandleTypeDef *handle)
{
    handle->hdmatx->State = HAL_DMA_STATE_READY;
    return HAL_OK;
}

void HAL_DMA_IRQHandler(DMA_HandleTypeDef *handle)
{
    (void)handle;
    assert(!"No hardware interrupts are generated by this test");
}

void HAL_SAI_IRQHandler(SAI_HandleTypeDef *handle)
{
    (void)handle;
    assert(!"No hardware interrupts are generated by this test");
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    assert((irq == DMA2_Stream4_IRQn || irq == SAI2_IRQn) &&
           priority == 4U && subpriority == 0U);
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq)
{
    assert(irq == DMA2_Stream4_IRQn || irq == SAI2_IRQn);
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    assert(irq == DMA2_Stream4_IRQn || irq == SAI2_IRQn);
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    assert(irq == DMA2_Stream4_IRQn || irq == SAI2_IRQn);
}

static void notification(void *context)
{
    (void)context;
    assert(allow_notifications);
    notifications++;
}

static void prepare_track(uint32_t rate)
{
    assert(audio_out_init(rate, notification, NULL) == AUDIO_OUT_OK);
    assert(audio_out_prime(pcm, pcm, PLAYER_PCM_FRAMES) == AUDIO_OUT_OK);
}

int main(void)
{
    AudioOutDiagnostics diagnostics;
    test_core.CCR = SCB_CCR_DC_Msk;
    dma_buffer_coherent = false;
    assert(audio_out_init(44100U, notification, NULL) == AUDIO_OUT_INVALID);
    audio_out_get_diagnostics(&diagnostics);
    assert(diagnostics.last_result == AUDIO_OUT_INVALID && coherency_checks == 1U);

    dma_buffer_coherent = true;
    prepare_track(44100U);
    assert(coherency_checks == 2U && codec_resets == 1U);
    {
        uint32_t cold_init_delay = codec_delay_ms_total;
        assert(cold_init_delay >= 300U);
        assert(audio_out_start() == AUDIO_OUT_OK);
        assert(audio_out_volume(0U) == AUDIO_OUT_OK);
        assert(audio_out_stop() == AUDIO_OUT_OK);

        expected_muted = true;
        codec_delay_ms_total = 0U;
        prepare_track(48000U);
        assert(codec_resets == 1U && codec_delay_ms_total == 0U);
        assert(audio_out_start() == AUDIO_OUT_OK);
        assert(audio_out_stop() == AUDIO_OUT_OK);
        codec_delay_ms_total = 0U;
        prepare_track(44100U);
        assert(codec_resets == 1U && codec_delay_ms_total == 0U);
        assert(audio_out_start() == AUDIO_OUT_OK);
        assert(audio_out_stop() == AUDIO_OUT_OK);
    }

    assert(audio_out_volume(25U) == AUDIO_OUT_OK);
    expected_muted = false;
    codec_delay_ms_total = 0U;
    prepare_track(48000U);
    assert(codec_resets == 1U && codec_delay_ms_total == 0U);
    assert(audio_out_start() == AUDIO_OUT_OK);
    assert(audio_out_stop() == AUDIO_OUT_OK);
    assert(dma_starts == 4U);

    assert(audio_out_volume(0U) == AUDIO_OUT_OK);
    prepare_track(44100U);
    fail_mute = true;
    assert(audio_out_start() == AUDIO_OUT_HW_ERROR);
    audio_out_get_diagnostics(&diagnostics);
    assert(dma_starts == 4U && diagnostics.last_result == AUDIO_OUT_HW_ERROR);
    assert((diagnostics.error_flags & AUDIO_OUT_ERROR_IO) != 0U);
    assert(diagnostics.i2c_status == HAL_TIMEOUT && diagnostics.i2c_error == 5U);

    fail_mute = false;
    expected_muted = true;
    prepare_track(44100U);
    assert(codec_resets == 2U);
    assert(audio_out_start() == AUDIO_OUT_OK);
    assert((test_audio_dma.FCR & DMA_SxFCR_FEIE) == 0U);
    /* Spurious HAL_DMA_ERROR_FE forwarded via SAI_DMAError must not fault playback. */
    active_dma_handle->ErrorCode = HAL_DMA_ERROR_FE;
    active_sai_handle->ErrorCode = HAL_SAI_ERROR_DMA;
    HAL_SAI_ErrorCallback(active_sai_handle);
    audio_out_get_diagnostics(&diagnostics);
    assert(diagnostics.error_flags == 0U && notifications == 0U);
    /* Real DMA transfer error (TE) must still fault immediately with 0x40000080. */
    allow_notifications = true;
    active_dma_handle->ErrorCode = HAL_DMA_ERROR_TE;
    active_sai_handle->ErrorCode = HAL_SAI_ERROR_DMA;
    HAL_SAI_ErrorCallback(active_sai_handle);
    allow_notifications = false;
    audio_out_get_diagnostics(&diagnostics);
    assert(diagnostics.error_flags == (AUDIO_OUT_ERROR_IO | HAL_SAI_ERROR_DMA) &&
           notifications == 1U);
    assert(audio_out_stop() == AUDIO_OUT_OK);

    {
        static int16_t pcm_a[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
        static int16_t pcm_b[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS];
        size_t i;
        uint32_t deinits_before;
        uint32_t resets_before;
        uint32_t i2c_before;
        uint32_t seq_before;

        for (i = 0; i < PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS; ++i) {
            pcm_a[i] = 0x1234;
            pcm_b[i] = -0x2345;
        }
        assert(audio_out_volume(25U) == AUDIO_OUT_OK);
        expected_muted = false;
        prepare_track(44100U);
        assert(audio_out_start() == AUDIO_OUT_OK);

        /* Simulate half 0 completing so sequence == 1 (odd) before reprime. */
        test_audio_dma.NDTR = PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS;
        allow_notifications = true;
        HAL_SAI_TxHalfCpltCallback(active_sai_handle);
        allow_notifications = false;
        assert(audio_out_progress().sequence == 1U);
        assert(audio_out_refill(1U, pcm, PLAYER_PCM_FRAMES) == AUDIO_OUT_OK);
        test_audio_dma.NDTR = 512U;

        deinits_before = sai_deinits;
        resets_before = codec_resets;
        i2c_before = i2c_writes;
        seq_before = audio_out_progress().sequence;

        assert(audio_out_reprime(pcm_a, pcm_b, PLAYER_PCM_FRAMES, true) == AUDIO_OUT_OK);
        assert(test_audio_dma.NDTR == PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * 2U);
        assert((test_audio_dma.FCR & DMA_SxFCR_FEIE) == 0U);
        assert((test_audio_sai.CR2 & SAI_xCR2_MUTE) == 0U);
        assert((test_audio_sai.CR1 & SAI_xCR1_DMAEN) != 0U);
        assert(sai_deinits == deinits_before &&
               codec_resets == resets_before &&
               i2c_writes == i2c_before);
        assert(audio_out_progress().sequence >= seq_before);
        assert(last_dma_samples != NULL &&
               last_dma_samples[0] == 0x1234 &&
               last_dma_samples[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS] == -0x2345);

        /* Next HalfCplt after reprime must stay aligned with half 0 without late fault. */
        test_audio_dma.NDTR = PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS;
        allow_notifications = true;
        HAL_SAI_TxHalfCpltCallback(active_sai_handle);
        allow_notifications = false;
        audio_out_get_diagnostics(&diagnostics);
        assert(diagnostics.error_flags == 0U);
        assert(audio_out_refill(audio_out_progress().sequence, pcm, PLAYER_PCM_FRAMES) == AUDIO_OUT_OK);

        /* Pause, then reprime with resume_now == false: stays muted & paused until resume. */
        assert(audio_out_pause() == AUDIO_OUT_OK);
        assert((test_audio_sai.CR2 & SAI_xCR2_MUTE) != 0U);
        assert((test_audio_sai.CR1 & SAI_xCR1_DMAEN) == 0U);
        deinits_before = sai_deinits;
        resets_before = codec_resets;
        i2c_before = i2c_writes;
        seq_before = audio_out_progress().sequence;

        assert(audio_out_reprime(pcm_b, pcm_a, PLAYER_PCM_FRAMES, false) == AUDIO_OUT_OK);
        assert(test_audio_dma.NDTR == PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS * 2U);
        assert((test_audio_dma.FCR & DMA_SxFCR_FEIE) == 0U);
        assert((test_audio_sai.CR2 & SAI_xCR2_MUTE) != 0U);
        assert((test_audio_sai.CR1 & SAI_xCR1_DMAEN) == 0U);
        assert(sai_deinits == deinits_before &&
               codec_resets == resets_before &&
               i2c_writes == i2c_before);
        assert(audio_out_progress().sequence >= seq_before);
        assert(last_dma_samples[0] == -0x2345 &&
               last_dma_samples[PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS] == 0x1234);

        assert(audio_out_resume() == AUDIO_OUT_OK);
        assert((test_audio_sai.CR2 & SAI_xCR2_MUTE) == 0U);
        assert((test_audio_sai.CR1 & SAI_xCR1_DMAEN) != 0U);
        test_audio_dma.NDTR = PLAYER_PCM_FRAMES * PLAYER_PCM_CHANNELS;
        allow_notifications = true;
        HAL_SAI_TxHalfCpltCallback(active_sai_handle);
        allow_notifications = false;
        audio_out_get_diagnostics(&diagnostics);
        assert(diagnostics.error_flags == 0U);
        assert(audio_out_stop() == AUDIO_OUT_OK);
    }

    /* 32 kHz PLLI2S + WM8994 5-band EQ, Timeslot-0 speaker/both routing, and sticky mute. */
    assert(audio_out_init(22050U, notification, NULL) == AUDIO_OUT_INVALID);
    assert(audio_out_init(96000U, notification, NULL) == AUDIO_OUT_INVALID);
    assert(audio_out_set_eq((AudioEqPreset)5) == AUDIO_OUT_INVALID);
    assert(audio_out_set_route((AudioOutputRoute)3) == AUDIO_OUT_INVALID);
    {
        static const int8_t bad_bands[AUDIO_EQ_BANDS] = {13, 0, 0, 0, 0};
        assert(audio_out_set_custom_eq(bad_bands) == AUDIO_OUT_INVALID);
    }
    assert(audio_out_set_balance(13) == AUDIO_OUT_INVALID);
    assert(audio_out_get_eq() == AUDIO_EQ_FLAT);
    assert(audio_out_get_route() == AUDIO_ROUTE_HEADPHONE);
    assert(audio_out_get_balance() == 0);
    assert(!audio_out_is_muted());

    assert(audio_out_set_eq(AUDIO_EQ_BASS) == AUDIO_OUT_OK);
    assert(audio_out_set_route(AUDIO_ROUTE_SPEAKER) == AUDIO_OUT_OK);
    assert(audio_out_get_eq() == AUDIO_EQ_BASS);
    assert(audio_out_get_route() == AUDIO_ROUTE_SPEAKER);

    expected_muted = false;
    prepare_track(32000U);
    assert(last_plli2s_n == 344U && last_plli2s_q == 7U && last_plli2s_divq == 1U);
    assert(active_sai_handle->Init.AudioFrequency == 32000U);
    assert(codec_registers[0x210] == 0x0063U);
    /* Speaker route uses AIF1 Timeslot 0 (0x0001) -> DAC2 with AIF1DAC1 enabled (0x030C)! */
    assert(codec_registers[0x05] == 0x030CU);
    assert(codec_registers[0x601] == 0x0000U && codec_registers[0x602] == 0x0000U);
    assert(codec_registers[0x604] == 0x0001U && codec_registers[0x605] == 0x0001U);
    assert(codec_registers[0x01] == 0x3003U && codec_registers[0x03] == 0x0300U);
    assert(codec_registers[0x498] == 0U && codec_registers[0x499] == 0U);
    /* Bass EQ programmed on AIF1 DAC1 EQ (0x480..0x481) + -4.5 dB headroom (0x01B4). */
    assert(codec_registers[0x480] == 0x8BD9U && codec_registers[0x481] == 0x6340U);
    assert(codec_registers[0x610] == 0x01B4U && codec_registers[0x611] == 0x01B4U);
    assert(codec_registers[0x612] == 0x01B4U && codec_registers[0x613] == 0x01B4U);
    assert(audio_out_start() == AUDIO_OUT_OK);

    /* Live EQ & Route switches while playing. */
    assert(audio_out_set_eq(AUDIO_EQ_VOCAL) == AUDIO_OUT_OK);
    assert(codec_registers[0x480] == 0x5361U && codec_registers[0x481] == 0x7B00U);
    assert(codec_registers[0x610] == 0x01B4U);

    assert(audio_out_set_eq(AUDIO_EQ_ROCK) == AUDIO_OUT_OK);
    assert(codec_registers[0x480] == 0x8355U && codec_registers[0x481] == 0x7400U);

    {
        static const int8_t custom_bands[AUDIO_EQ_BANDS] = {6, 0, 0, 0, -6};
        assert(audio_out_set_custom_eq(custom_bands) == AUDIO_OUT_OK);
    }
    assert(audio_out_set_eq(AUDIO_EQ_CUSTOM) == AUDIO_OUT_OK);
    assert(codec_registers[0x480] == 0x9319U && codec_registers[0x481] == 0x6180U);
    assert(codec_registers[0x610] == 0x01B0U);
    assert(audio_out_set_balance(-6) == AUDIO_OUT_OK);
    assert(audio_out_get_balance() == -6);
    assert(audio_out_set_balance(0) == AUDIO_OUT_OK);

    assert(audio_out_set_eq(AUDIO_EQ_FLAT) == AUDIO_OUT_OK);
    assert(codec_registers[0x480] == 0x6318U && codec_registers[0x481] == 0x6300U);
    assert(codec_registers[0x610] == 0x01C0U && codec_registers[0x612] == 0x01C0U);

    assert(audio_out_set_route(AUDIO_ROUTE_BOTH) == AUDIO_OUT_OK);
    assert(codec_registers[0x05] == 0x030FU);
    assert(codec_registers[0x601] == 0x0001U && codec_registers[0x602] == 0x0001U);
    assert(codec_registers[0x604] == 0x0001U && codec_registers[0x605] == 0x0001U);
    assert(codec_registers[0x01] == 0x3303U && codec_registers[0x03] == 0x0330U);

    assert(audio_out_set_route(AUDIO_ROUTE_HEADPHONE) == AUDIO_OUT_OK);
    assert(codec_registers[0x05] == 0x0303U);
    assert(codec_registers[0x601] == 0x0001U && codec_registers[0x602] == 0x0001U);
    assert(codec_registers[0x604] == 0x0000U && codec_registers[0x605] == 0x0000U);
    assert(codec_registers[0x01] == 0x0303U && codec_registers[0x03] == 0x0030U);

    /* Changing volume or unmuting while paused must NOT leave WM8994 soft-muted on resume! */
    assert(audio_out_pause() == AUDIO_OUT_OK);
    assert(audio_out_volume(60U) == AUDIO_OUT_OK);
    assert(audio_out_resume() == AUDIO_OUT_OK);
    assert(codec_registers[0x420] == 0x0010U && codec_registers[0x422] == 0x0010U);
    assert(audio_out_set_mute(true) == AUDIO_OUT_OK);
    assert(audio_out_pause() == AUDIO_OUT_OK);
    assert(audio_out_set_mute(false) == AUDIO_OUT_OK);
    assert(audio_out_resume() == AUDIO_OUT_OK);
    assert(codec_registers[0x420] == 0x0010U && codec_registers[0x422] == 0x0010U);

    /* Sticky mute: changing volume, pausing/resuming, or switching tracks stays muted! */
    assert(audio_out_set_mute(true) == AUDIO_OUT_OK);
    assert(audio_out_is_muted());
    assert((codec_registers[0x420] & 0x0200U) != 0U && (codec_registers[0x422] & 0x0200U) != 0U);
    assert(audio_out_volume(80U) == AUDIO_OUT_OK);
    assert((codec_registers[0x420] & 0x0200U) != 0U && (codec_registers[0x422] & 0x0200U) != 0U);
    assert((codec_registers[0x1C] & 0x3FU) == VOLUME_CONVERT(80U));
    assert(audio_out_pause() == AUDIO_OUT_OK);
    assert(audio_out_resume() == AUDIO_OUT_OK);
    assert((codec_registers[0x420] & 0x0200U) != 0U && (codec_registers[0x422] & 0x0200U) != 0U);
    assert(audio_out_stop() == AUDIO_OUT_OK);

    expected_muted = true;
    prepare_track(44100U);
    assert(audio_out_start() == AUDIO_OUT_OK);
    assert((codec_registers[0x420] & 0x0200U) != 0U && (codec_registers[0x422] & 0x0200U) != 0U);
    assert(audio_out_set_mute(false) == AUDIO_OUT_OK);
    assert(!audio_out_is_muted());
    assert(codec_registers[0x420] == 0x0010U && codec_registers[0x422] == 0x0010U);

    /* Live I2C fault during active playback quiets SAI/DMA safely and records AUDIO_OUT_ERROR_IO. */
    fail_mute = true;
    assert(audio_out_set_mute(true) == AUDIO_OUT_HW_ERROR);
    fail_mute = false;
    audio_out_get_diagnostics(&diagnostics);
    assert((diagnostics.error_flags & AUDIO_OUT_ERROR_IO) != 0U);
    assert((test_audio_sai.CR2 & SAI_xCR2_MUTE) != 0U);
    assert((test_audio_sai.CR1 & SAI_xCR1_DMAEN) == 0U);
    assert(audio_out_set_mute(false) == AUDIO_OUT_OK);
    assert(audio_out_stop() == AUDIO_OUT_OK);

    puts("PASS: actual WM8994 startup preserves zero volume across tracks before DMA");
    puts("PASS: startup mute I/O failure is reported without starting DMA");
    return 0;
}
