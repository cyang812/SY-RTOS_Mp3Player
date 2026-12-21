#include "display.h"
#include <assert.h>
#include <string.h>
#include "boot_splash.h"
#include "control_bus.h"
#include "os.h"
#include "stm32f7xx_hal.h"
#include "stm32746g_discovery_sdram.h"
#include "stm32746g_discovery_qspi.h"
#include "rk043fn48h.h"

#define DISPLAY_MPU_REGION5_BASE        0xC0000000U
#define DISPLAY_MPU_REGION5_END         0xC0080000U
#define DISPLAY_VSYNC_TIMEOUT_MS        50U
#define DISPLAY_DMA2D_TIMEOUT_MS        50U
#define DISPLAY_DMA2D_MAX_WIDTH         0x3FFFU
#define DISPLAY_DMA2D_MAX_HEIGHT        0xFFFFU
#define DISPLAY_DMA2D_MAX_OFFSET        0x3FFFU
#define DISP_EVT_VSYNC                  (1U << 0)
#define DISP_EVT_DMA2D_DONE             (1U << 1)
#define DISP_EVT_DMA2D_ERR              (1U << 2)
#define DISPLAY_BKPSRAM_BYTES           4096U
#define DISPLAY_QSPI_PAGE_BYTES         256U
#define DISPLAY_QSPI_READ_CHUNK_BYTES   4096U
#define DISPLAY_QSPI_INDIRECT_PRESCALER 5U
#define DISPLAY_QSPI_CMD_TIMEOUT_MS     100U
#define DISPLAY_QSPI_PROG_TIMEOUT_MS    100U
#define DISPLAY_QSPI_ERASE_TIMEOUT_MS   800U

#define JEDEC_CMD_WRITE_ENABLE        0x06U
#define JEDEC_CMD_PAGE_PROGRAM        0x02U
#define JEDEC_CMD_READ_DATA           0x03U
#define JEDEC_CMD_READ_STATUS_REG     0x05U
#define JEDEC_CMD_SUBSECTOR_ERASE_4K  0x20U
#define JEDEC_SR_WIP                  0x01U

typedef struct {
    int32_t x1;
    int32_t y1;
    int32_t x2;
    int32_t y2;
    bool valid;
} DirtyRect;

extern QSPI_HandleTypeDef QSPIHandle;

static LTDC_HandleTypeDef lcd;
static DMA2D_HandleTypeDef dma2d;
static SDRAM_HandleTypeDef sdram;
static OsEventFlags sync_events;
static OsMutex qspi_mutex;
static volatile DisplayDiagnostics diagnostics;
static bool ready;
static volatile bool task_sync;
static volatile bool qspi_mutex_ready;
static volatile bool ota_quiesced;
static bool backlight_on;
static bool font_mapped;
static bool bkpsram_ready;
static uint32_t front_fb;
static uint32_t back_fb;
static DirtyRect prev_dirty;
static DirtyRect curr_dirty;
static bool frame_started;
static bool hud_visible;

#ifdef __ICCARM__
#pragma location = ".sdram"
#pragma data_alignment = 32
__no_init
#else
_Alignas(32)
#endif
static uint16_t hud_fb[DISPLAY_HUD_WIDTH * DISPLAY_HUD_HEIGHT];

static void lcd_pins(void)
{
    GPIO_InitTypeDef pins = {0};
    __HAL_RCC_LTDC_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();
    __HAL_RCC_GPIOI_CLK_ENABLE();
    __HAL_RCC_GPIOJ_CLK_ENABLE();
    __HAL_RCC_GPIOK_CLK_ENABLE();
    pins.Mode = GPIO_MODE_AF_PP;
    pins.Pull = GPIO_NOPULL;
    pins.Speed = GPIO_SPEED_FREQ_HIGH;
    pins.Alternate = GPIO_AF14_LTDC;
    pins.Pin = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOE, &pins);
    pins.Alternate = GPIO_AF9_LTDC;
    pins.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOG, &pins);
    pins.Alternate = GPIO_AF14_LTDC;
    pins.Pin = GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOI, &pins);
    pins.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_3 | GPIO_PIN_4 |
               GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7 | GPIO_PIN_8 | GPIO_PIN_9 |
               GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_13 | GPIO_PIN_14 | GPIO_PIN_15;
    HAL_GPIO_Init(GPIOJ, &pins);
    pins.Pin = GPIO_PIN_0 | GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_4 | GPIO_PIN_5 | GPIO_PIN_6 | GPIO_PIN_7;
    HAL_GPIO_Init(GPIOK, &pins);
    pins.Mode = GPIO_MODE_OUTPUT_PP;
    pins.Pin = GPIO_PIN_12;
    HAL_GPIO_Init(GPIOI, &pins);
    pins.Pin = GPIO_PIN_3;
    HAL_GPIO_Init(GPIOK, &pins);
}

static bool failed(uint32_t stage, HAL_StatusTypeDef status)
{
    diagnostics.stage = stage;
    diagnostics.hal_status = (uint32_t)status;
    return false;
}

static void memory_policy(void)
{
    MPU_Region_InitTypeDef region = {0};
    uint8_t number;
    __DSB();
    region.Enable = MPU_REGION_ENABLE;
    region.Number = MPU_REGION_NUMBER0;
    region.BaseAddress = 0x60000000U;
    region.Size = MPU_REGION_SIZE_512MB;
    region.AccessPermission = MPU_REGION_NO_ACCESS;
    region.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;
    region.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
    region.IsShareable = MPU_ACCESS_SHAREABLE;
    region.TypeExtField = MPU_TEX_LEVEL0;
    region.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    HAL_MPU_ConfigRegion(&region);
    region.Number = MPU_REGION_NUMBER1;
    region.BaseAddress = 0x80000000U;
    HAL_MPU_ConfigRegion(&region);
    region.Number = MPU_REGION_NUMBER2;
    region.BaseAddress = 0xC0000000U;
    region.Size = MPU_REGION_SIZE_256MB;
    HAL_MPU_ConfigRegion(&region);
    region.Number = MPU_REGION_NUMBER3;
    region.BaseAddress = 0x2004C000U;
    region.Size = MPU_REGION_SIZE_16KB;
    region.AccessPermission = MPU_REGION_FULL_ACCESS;
    region.TypeExtField = MPU_TEX_LEVEL1;
    HAL_MPU_ConfigRegion(&region);
    region.Enable = MPU_REGION_DISABLE;
    region.BaseAddress = 0U;
    for (number = MPU_REGION_NUMBER4; number <= MPU_REGION_NUMBER6; ++number) {
        region.Number = number;
        HAL_MPU_ConfigRegion(&region);
    }
    __DSB();
    __ISB();
    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
}

static void allow_memory(uint8_t number, uint32_t base, uint8_t size, uint8_t permission,
                         uint8_t tex, uint8_t cacheable, uint8_t bufferable, uint8_t shareable)
{
    MPU_Region_InitTypeDef region = {0};
    region.Enable = MPU_REGION_ENABLE;
    region.Number = number;
    region.BaseAddress = base;
    region.Size = size;
    region.AccessPermission = permission;
    region.TypeExtField = tex;
    region.IsCacheable = cacheable;
    region.IsBufferable = bufferable;
    region.IsShareable = shareable;
    region.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    __DSB();
    HAL_MPU_ConfigRegion(&region);
    __DSB();
    __ISB();
}

static bool sdram_command(uint32_t mode, uint32_t refresh, uint32_t value)
{
    FMC_SDRAM_CommandTypeDef command = {0};
    HAL_StatusTypeDef result;
    command.CommandMode = mode;
    command.CommandTarget = FMC_SDRAM_CMD_TARGET_BANK1;
    command.AutoRefreshNumber = refresh;
    command.ModeRegisterDefinition = value;
    result = HAL_SDRAM_SendCommand(&sdram, &command, 100U);
    return result == HAL_OK || failed(1, result);
}

static bool memory_init(void)
{
    FMC_SDRAM_TimingTypeDef timing = {0};
    HAL_StatusTypeDef result;
    sdram.Instance = FMC_SDRAM_DEVICE;
    sdram.Init.SDBank = FMC_SDRAM_BANK1;
    sdram.Init.ColumnBitsNumber = FMC_SDRAM_COLUMN_BITS_NUM_8;
    sdram.Init.RowBitsNumber = FMC_SDRAM_ROW_BITS_NUM_12;
    sdram.Init.MemoryDataWidth = FMC_SDRAM_MEM_BUS_WIDTH_16;
    sdram.Init.InternalBankNumber = FMC_SDRAM_INTERN_BANKS_NUM_4;
    sdram.Init.CASLatency = FMC_SDRAM_CAS_LATENCY_2;
    sdram.Init.WriteProtection = FMC_SDRAM_WRITE_PROTECTION_DISABLE;
    /* HCLK/3 keeps the pinned BSP's conservative 100MHz timings valid at 216MHz. */
    sdram.Init.SDClockPeriod = FMC_SDRAM_CLOCK_PERIOD_3;
    sdram.Init.ReadBurst = FMC_SDRAM_RBURST_ENABLE;
    sdram.Init.ReadPipeDelay = FMC_SDRAM_RPIPE_DELAY_0;
    timing.LoadToActiveDelay = 2;
    timing.ExitSelfRefreshDelay = 7;
    timing.SelfRefreshTime = 4;
    timing.RowCycleDelay = 7;
    timing.WriteRecoveryTime = 2;
    timing.RPDelay = 2;
    timing.RCDDelay = 2;
    BSP_SDRAM_MspInit(&sdram, NULL);
    /* The reset-enabled, unused NOR bank can stall FMC through M7 speculation. */
    CLEAR_BIT(FMC_NORSRAM_DEVICE->BTCR[0], FMC_BCR1_MBKEN);
    HAL_NVIC_DisableIRQ(SDRAM_DMAx_IRQn);
    result = HAL_SDRAM_Init(&sdram, &timing);
    if (result != HAL_OK) {
        return failed(1, result);
    }
    if (!sdram_command(FMC_SDRAM_CMD_CLK_ENABLE, 1, 0)) {
        return false;
    }
    HAL_Delay(1U);
    if (!sdram_command(FMC_SDRAM_CMD_PALL, 1, 0) ||
        !sdram_command(FMC_SDRAM_CMD_AUTOREFRESH_MODE, 8, 0) ||
        !sdram_command(FMC_SDRAM_CMD_LOAD_MODE, 1,
                       SDRAM_MODEREG_BURST_LENGTH_1 | SDRAM_MODEREG_BURST_TYPE_SEQUENTIAL |
                       SDRAM_MODEREG_CAS_LATENCY_2 | SDRAM_MODEREG_OPERATING_MODE_STANDARD |
                       SDRAM_MODEREG_WRITEBURST_MODE_SINGLE)) {
        return false;
    }
    result = HAL_SDRAM_ProgramRefreshRate(&sdram, HAL_RCC_GetHCLKFreq() / 3U / 128000U - 20U);
    return result == HAL_OK || failed(1, result);
}

static bool in_noncacheable_region5(uintptr_t start, size_t bytes)
{
    return start >= (uintptr_t)DISPLAY_MPU_REGION5_BASE &&
           start < (uintptr_t)DISPLAY_MPU_REGION5_END &&
           bytes <= (size_t)((uintptr_t)DISPLAY_MPU_REGION5_END - start);
}

void display_dcache_clean_range(const void *addr, size_t bytes)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t aligned_start;
    uintptr_t aligned_end;
    if (addr == NULL || bytes == 0U || (SCB->CCR & SCB_CCR_DC_Msk) == 0U) {
        return;
    }
    start = (uintptr_t)addr;
    if (in_noncacheable_region5(start, bytes)) {
        return;
    }
    aligned_start = start & ~(uintptr_t)31U;
    end = start + bytes;
    if (end < start) {
        return;
    }
    aligned_end = (end + 31U) & ~(uintptr_t)31U;
    if (aligned_end < end) {
        return;
    }
    SCB_CleanDCache_by_Addr((uint32_t *)aligned_start, (int32_t)(aligned_end - aligned_start));
}

void display_dcache_invalidate_range(void *addr, size_t bytes)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t aligned_start;
    uintptr_t aligned_end;
    if (addr == NULL || bytes == 0U || (SCB->CCR & SCB_CCR_DC_Msk) == 0U) {
        return;
    }
    start = (uintptr_t)addr;
    if (in_noncacheable_region5(start, bytes)) {
        return;
    }
    aligned_start = start & ~(uintptr_t)31U;
    end = start + bytes;
    if (end < start) {
        return;
    }
    aligned_end = (end + 31U) & ~(uintptr_t)31U;
    if (aligned_end < end) {
        return;
    }
    SCB_InvalidateDCache_by_Addr((uint32_t *)aligned_start, (int32_t)(aligned_end - aligned_start));
}

static void dma2d_xfer_cplt(DMA2D_HandleTypeDef *hdma2d)
{
    if (hdma2d == &dma2d && task_sync) {
        (void)os_event_set_from_isr(&sync_events, DISP_EVT_DMA2D_DONE);
    }
}

static void dma2d_xfer_error(DMA2D_HandleTypeDef *hdma2d)
{
    if (hdma2d == &dma2d && task_sync) {
        (void)os_event_set_from_isr(&sync_events, DISP_EVT_DMA2D_ERR);
    }
}

static void dma2d_disable_it_safe(void)
{
    /* Include DMA2D_CR_START in the clear mask (writing 0 has no effect in HW) so a transfer
     * completing between reading and writing CR cannot be restarted by writing START=1 back. */
    CLEAR_BIT(dma2d.Instance->CR, DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE);
}

static uint32_t fb_address(uint32_t index)
{
    return index == 0U ? DISPLAY_FB0_ADDR : DISPLAY_FB1_ADDR;
}

static bool valid_sync_context(void)
{
    return __get_IPSR() == 0U && __get_PRIMASK() == 0U &&
           __get_BASEPRI() == 0U && __get_FAULTMASK() == 0U;
}

static void rotate_framebuffer_180(uint16_t *framebuffer)
{
    size_t count = (size_t)DISPLAY_WIDTH * DISPLAY_HEIGHT;
    size_t i;
    for (i = 0U; i < count / 2U; ++i) {
        uint16_t tmp = framebuffer[i];
        framebuffer[i] = framebuffer[count - 1U - i];
        framebuffer[count - 1U - i] = tmp;
    }
}

bool display_init(void)
{
    RCC_PeriphCLKInitTypeDef clocks = {0};
    LTDC_LayerCfgTypeDef layer = {0};
    HAL_StatusTypeDef result;
    uint8_t identity = 0;
    uint8_t polling = 0;
    uint32_t attempt;
    ready = false;
    task_sync = false;
    qspi_mutex_ready = false;
    ota_quiesced = false;
    backlight_on = false;
    font_mapped = false;
    bkpsram_ready = false;
    front_fb = 0U;
    back_fb = 1U;
    memset(&prev_dirty, 0, sizeof prev_dirty);
    memset(&curr_dirty, 0, sizeof curr_dirty);
    memset(&dma2d, 0, sizeof dma2d);
    frame_started = false;
    hud_visible = false;
    diagnostics.touch_identity = 0U;
    diagnostics.dma2d_ops = 0U;
    diagnostics.dma2d_errors = 0U;
    diagnostics.vsync_waits = 0U;
    diagnostics.vsync_timeouts = 0U;
    diagnostics.active_fb = 0U;
    diagnostics.layer0_alpha = 255U;
    diagnostics.hud_visible = false;
    memory_policy();
    if (!control_bus_init()) {
        return failed(1, HAL_ERROR);
    }
    if (!memory_init()) {
        return false;
    }
    allow_memory(MPU_REGION_NUMBER5, 0xC0000000U, MPU_REGION_SIZE_512KB,
                 MPU_REGION_FULL_ACCESS, MPU_TEX_LEVEL1,
                 MPU_ACCESS_NOT_CACHEABLE, MPU_ACCESS_NOT_BUFFERABLE,
                 MPU_ACCESS_SHAREABLE);
    allow_memory(MPU_REGION_NUMBER4, 0xC0000000U, MPU_REGION_SIZE_8MB,
                 MPU_REGION_FULL_ACCESS, MPU_TEX_LEVEL1,
                 MPU_ACCESS_CACHEABLE, MPU_ACCESS_BUFFERABLE,
                 MPU_ACCESS_NOT_SHAREABLE);
    HAL_RCCEx_GetPeriphCLKConfig(&clocks);
    clocks.PeriphClockSelection = RCC_PERIPHCLK_LTDC;
    clocks.PLLSAI.PLLSAIN = 192;
    clocks.PLLSAI.PLLSAIR = RK043FN48H_FREQUENCY_DIVIDER;
    clocks.PLLSAIDivR = RCC_PLLSAIDIVR_4;
    result = HAL_RCCEx_PeriphCLKConfig(&clocks);
    if (result != HAL_OK) {
        return failed(2, result);
    }
    lcd.Instance = LTDC;
    lcd.Init.HorizontalSync = RK043FN48H_HSYNC - 1U;
    lcd.Init.VerticalSync = RK043FN48H_VSYNC - 1U;
    lcd.Init.AccumulatedHBP = RK043FN48H_HSYNC + RK043FN48H_HBP - 1U;
    lcd.Init.AccumulatedVBP = RK043FN48H_VSYNC + RK043FN48H_VBP - 1U;
    lcd.Init.AccumulatedActiveW = DISPLAY_WIDTH + RK043FN48H_HSYNC + RK043FN48H_HBP - 1U;
    lcd.Init.AccumulatedActiveH = DISPLAY_HEIGHT + RK043FN48H_VSYNC + RK043FN48H_VBP - 1U;
    lcd.Init.TotalWidth = DISPLAY_WIDTH + RK043FN48H_HSYNC + RK043FN48H_HBP + RK043FN48H_HFP - 1U;
    lcd.Init.TotalHeigh = DISPLAY_HEIGHT + RK043FN48H_VSYNC + RK043FN48H_VBP + RK043FN48H_VFP - 1U;
    lcd.Init.HSPolarity = LTDC_HSPOLARITY_AL;
    lcd.Init.VSPolarity = LTDC_VSPOLARITY_AL;
    lcd.Init.DEPolarity = LTDC_DEPOLARITY_AL;
    lcd.Init.PCPolarity = LTDC_PCPOLARITY_IPC;
    lcd.Init.Backcolor.Red = 0U;
    lcd.Init.Backcolor.Green = 0U;
    lcd.Init.Backcolor.Blue = 0U;
    lcd_pins();
    __HAL_RCC_DMA2D_CLK_ENABLE();
    dma2d.Instance = DMA2D;
    dma2d.Init.Mode = DMA2D_R2M;
    dma2d.Init.ColorMode = DMA2D_OUTPUT_RGB565;
    dma2d.Init.OutputOffset = 0U;
    dma2d.XferCpltCallback = dma2d_xfer_cplt;
    dma2d.XferErrorCallback = dma2d_xfer_error;
    result = HAL_DMA2D_Init(&dma2d);
    if (result != HAL_OK) {
        return failed(2, result);
    }
    result = HAL_LTDC_Init(&lcd);
    if (result != HAL_OK) {
        return failed(2, result);
    }
    boot_splash_render_screen((uint16_t *)DISPLAY_FB0_ADDR, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    rotate_framebuffer_180((uint16_t *)DISPLAY_FB0_ADDR);
    memcpy((void *)DISPLAY_FB1_ADDR, (const void *)DISPLAY_FB0_ADDR, DISPLAY_FB_BYTES);
    layer.WindowX1 = DISPLAY_WIDTH;
    layer.WindowY1 = DISPLAY_HEIGHT;
    layer.PixelFormat = LTDC_PIXEL_FORMAT_RGB565;
    layer.FBStartAdress = DISPLAY_FB0_ADDR;
    layer.Alpha = 255U;
    layer.BlendingFactor1 = LTDC_BLENDING_FACTOR1_CA;
    layer.BlendingFactor2 = LTDC_BLENDING_FACTOR2_CA;
    layer.ImageWidth = DISPLAY_WIDTH;
    layer.ImageHeight = DISPLAY_HEIGHT;
    result = HAL_LTDC_ConfigLayer(&lcd, &layer, 0);
    if (result != HAL_OK) {
        return failed(2, result);
    }
    HAL_GPIO_WritePin(GPIOI, GPIO_PIN_12, GPIO_PIN_SET);
    HAL_GPIO_WritePin(GPIOK, GPIO_PIN_3, GPIO_PIN_SET);
    backlight_on = true;
    /* FT5336 Trsi requires 200 ms after reset/power-up before register access. */
    HAL_Delay(200U);
    for (attempt = 0; attempt < 3U; ++attempt) {
        if (!control_bus_read(0x70U, 0xA8U, CONTROL_BUS_REG8, &identity, 1)) {
            return failed(3, HAL_ERROR);
        }
        diagnostics.touch_identity = identity;
        if (identity == 0x51U) {
            break;
        }
    }
    if (identity != 0x51U ||
        !control_bus_write(0x70U, 0xA4U, CONTROL_BUS_REG8, &polling, 1)) {
        return failed(3, HAL_ERROR);
    }
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
    __HAL_RCC_BKPSRAM_CLK_ENABLE();
    bkpsram_ready = true;
    diagnostics.qspi_error = BSP_QSPI_Init();
    if (diagnostics.qspi_error == QSPI_OK) {
        diagnostics.qspi_error = BSP_QSPI_EnableMemoryMappedMode();
        font_mapped = diagnostics.qspi_error == QSPI_OK;
        if (font_mapped) {
            allow_memory(MPU_REGION_NUMBER6, 0x90000000U, MPU_REGION_SIZE_16MB,
                         MPU_REGION_PRIV_RO_URO, MPU_TEX_LEVEL0,
                         MPU_ACCESS_CACHEABLE, MPU_ACCESS_NOT_BUFFERABLE,
                         MPU_ACCESS_NOT_SHAREABLE);
        }
    }
    diagnostics.stage = 0;
    ready = true;
    return true;
}

void display_set_backlight(bool on)
{
    if (!ready) {
        return;
    }
    backlight_on = on;
    HAL_GPIO_WritePin(GPIOK, GPIO_PIN_3, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

bool display_backlight_enabled(void)
{
    return ready && backlight_on;
}

bool display_enable_task_sync(void)
{
    OsResult result;
    uint32_t mask;
    if (__get_IPSR() != 0U || __get_BASEPRI() != 0U || __get_FAULTMASK() != 0U) {
        return failed(5U, HAL_ERROR);
    }
    if (!ready) {
        return failed(5U, HAL_ERROR);
    }
    if (task_sync) {
        return true;
    }
    result = os_event_init(&sync_events, 0U);
    if (result != OS_SUCCESS) {
        return failed(5U, HAL_ERROR);
    }
    result = os_mutex_init(&qspi_mutex, OS_MUTEX_NORMAL);
    if (result != OS_SUCCESS) {
        return failed(5U, HAL_ERROR);
    }
    mask = __get_PRIMASK();
    __disable_irq();
    __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
    __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
    HAL_NVIC_SetPriority(LTDC_IRQn, 8U, 0U);
    HAL_NVIC_ClearPendingIRQ(LTDC_IRQn);
    HAL_NVIC_EnableIRQ(LTDC_IRQn);
    dma2d_disable_it_safe();
    __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
    HAL_NVIC_SetPriority(DMA2D_IRQn, 7U, 0U);
    HAL_NVIC_ClearPendingIRQ(DMA2D_IRQn);
    HAL_NVIC_EnableIRQ(DMA2D_IRQn);
    qspi_mutex_ready = true;
    task_sync = true;
    __set_PRIMASK(mask);
    return true;
}

void display_ltdc_irq(void)
{
    if (ready && lcd.Instance != NULL) {
        HAL_LTDC_IRQHandler(&lcd);
    }
}

void display_dma2d_irq(void)
{
    if (ready && dma2d.Instance != NULL) {
        HAL_DMA2D_IRQHandler(&dma2d);
    }
}

void HAL_LTDC_ReloadEventCallback(LTDC_HandleTypeDef *hltdc)
{
    if (hltdc == &lcd && task_sync) {
        (void)os_event_set_from_isr(&sync_events, DISP_EVT_VSYNC);
    }
}

static bool dma2d_addr_valid(const void *ptr)
{
    if (ptr == NULL) {
        return false;
    }
#if UINTPTR_MAX > UINT32_MAX
    if ((uintptr_t)ptr > (uintptr_t)UINT32_MAX) {
        return false;
    }
#endif
    return true;
}

static bool dma2d_compute_span_bytes(uint32_t stride_px, uint32_t width, uint32_t height,
                                     size_t bpp, size_t *out_bytes)
{
    uint64_t pixels = (uint64_t)(height - 1U) * (uint64_t)stride_px + (uint64_t)width;
    uint64_t bytes = pixels * (uint64_t)bpp;
    if (bytes == 0U || bytes > UINT64_C(0x7FFFFFC0)) {
        return false;
    }
    *out_bytes = (size_t)bytes;
    return true;
}

static bool dma2d_execute(bool blending, uint32_t src1, uint32_t src2,
                          uint32_t dst_addr, uint32_t width, uint32_t height)
{
    HAL_StatusTypeDef result;
    uint32_t mask;
    if (task_sync && valid_sync_context()) {
        uint32_t matched = 0U;
        OsResult wait_res;
        mask = __get_PRIMASK();
        __disable_irq();
        dma2d_disable_it_safe();
        __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        __set_PRIMASK(mask);

        (void)os_event_clear(&sync_events, DISP_EVT_DMA2D_DONE | DISP_EVT_DMA2D_ERR);

        mask = __get_PRIMASK();
        __disable_irq();
        dma2d_disable_it_safe();
        __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        result = blending ? HAL_DMA2D_BlendingStart_IT(&dma2d, src1, src2, dst_addr, width, height)
                          : HAL_DMA2D_Start_IT(&dma2d, src1, dst_addr, width, height);
        if (result != HAL_OK) {
            dma2d_disable_it_safe();
            __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        }
        __set_PRIMASK(mask);
        if (result != HAL_OK) {
            (void)HAL_DMA2D_Abort(&dma2d);
            diagnostics.dma2d_errors++;
            return false;
        }
        wait_res = os_event_wait(&sync_events, DISP_EVT_DMA2D_DONE | DISP_EVT_DMA2D_ERR,
                                 OS_EVENT_ANY, true, DISPLAY_DMA2D_TIMEOUT_MS, &matched);
        if (wait_res != OS_SUCCESS || (matched & DISP_EVT_DMA2D_ERR) != 0U ||
            (matched & DISP_EVT_DMA2D_DONE) == 0U) {
            mask = __get_PRIMASK();
            __disable_irq();
            dma2d_disable_it_safe();
            __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
            __set_PRIMASK(mask);
            (void)HAL_DMA2D_Abort(&dma2d);
            __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
            diagnostics.dma2d_errors++;
            return false;
        }
        mask = __get_PRIMASK();
        __disable_irq();
        dma2d_disable_it_safe();
        __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        __set_PRIMASK(mask);
        diagnostics.dma2d_ops++;
        return true;
    }
    dma2d_disable_it_safe();
    __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
    result = blending ? HAL_DMA2D_BlendingStart(&dma2d, src1, src2, dst_addr, width, height)
                      : HAL_DMA2D_Start(&dma2d, src1, dst_addr, width, height);
    if (result != HAL_OK || HAL_DMA2D_PollForTransfer(&dma2d, DISPLAY_DMA2D_TIMEOUT_MS) != HAL_OK) {
        (void)HAL_DMA2D_Abort(&dma2d);
        __HAL_DMA2D_CLEAR_FLAG(&dma2d, DMA2D_FLAG_TC | DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        diagnostics.dma2d_errors++;
        return false;
    }
    diagnostics.dma2d_ops++;
    return true;
}

bool display_dma2d_fill_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                               uint32_t width, uint32_t height,
                               uint32_t argb8888_color, uint8_t opa)
{
    uint32_t dst_offset;
    uint32_t dst_addr;
    size_t dst_span;
    bool ok;
    if (!ready || !dma2d_addr_valid(dst) || width == 0U || height == 0U ||
        dst_stride_px < width || width > DISPLAY_DMA2D_MAX_WIDTH ||
        height > DISPLAY_DMA2D_MAX_HEIGHT) {
        return false;
    }
    dst_offset = dst_stride_px - width;
    if (dst_offset > DISPLAY_DMA2D_MAX_OFFSET) {
        return false;
    }
    if (opa == 0U) {
        return true;
    }
    if (!dma2d_compute_span_bytes(dst_stride_px, width, height, sizeof(uint16_t), &dst_span)) {
        return false;
    }
    dst_addr = (uint32_t)(uintptr_t)dst;
    display_dcache_clean_range(dst, dst_span);

    dma2d.Init.ColorMode = DMA2D_OUTPUT_RGB565;
    dma2d.Init.OutputOffset = dst_offset;
    if (opa >= 253U) {
        dma2d.Init.Mode = DMA2D_R2M;
        if (HAL_DMA2D_Init(&dma2d) != HAL_OK) {
            diagnostics.dma2d_errors++;
            return false;
        }
        ok = dma2d_execute(false, argb8888_color | UINT32_C(0xFF000000), 0U,
                           dst_addr, width, height);
    } else {
        dma2d.Init.Mode = DMA2D_M2M_BLEND;
        if (HAL_DMA2D_Init(&dma2d) != HAL_OK) {
            diagnostics.dma2d_errors++;
            return false;
        }
        /* A8 + REPLACE_ALPHA uses FGCOLR for solid RGB and ALPHA[7:0] for opa; FGMAR dummy reads stay within dst_span. */
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputOffset = 0U;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputColorMode = DMA2D_INPUT_A8;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].AlphaMode = DMA2D_REPLACE_ALPHA;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputAlpha =
            ((uint32_t)opa << 24U) | (argb8888_color & UINT32_C(0x00FFFFFF));
        if (HAL_DMA2D_ConfigLayer(&dma2d, DMA2D_FOREGROUND_LAYER) != HAL_OK) {
            diagnostics.dma2d_errors++;
            return false;
        }
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputOffset = dst_offset;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputColorMode = DMA2D_INPUT_RGB565;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].AlphaMode = DMA2D_NO_MODIF_ALPHA;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputAlpha = 0xFFU;
        if (HAL_DMA2D_ConfigLayer(&dma2d, DMA2D_BACKGROUND_LAYER) != HAL_OK) {
            diagnostics.dma2d_errors++;
            return false;
        }
        ok = dma2d_execute(true, dst_addr, dst_addr, dst_addr, width, height);
    }
    display_dcache_invalidate_range(dst, dst_span);
    return ok;
}

bool display_dma2d_blit_to_rgb565(uint16_t *dst, uint32_t dst_stride_px,
                                  const void *src, uint32_t src_stride_px,
                                  uint32_t src_format,
                                  uint32_t width, uint32_t height, uint8_t opa)
{
    uint32_t dst_offset;
    uint32_t src_offset;
    uint32_t dst_addr;
    uint32_t src_addr;
    size_t src_bpp;
    size_t src_span;
    size_t dst_span;
    bool blending;
    bool ok;
    if (!ready || !dma2d_addr_valid(dst) || !dma2d_addr_valid(src) ||
        width == 0U || height == 0U || dst_stride_px < width || src_stride_px < width ||
        width > DISPLAY_DMA2D_MAX_WIDTH || height > DISPLAY_DMA2D_MAX_HEIGHT) {
        return false;
    }
    if (src_format != DISPLAY_DMA2D_FMT_RGB565 && src_format != DISPLAY_DMA2D_FMT_ARGB8888) {
        return false;
    }
    dst_offset = dst_stride_px - width;
    src_offset = src_stride_px - width;
    if (dst_offset > DISPLAY_DMA2D_MAX_OFFSET || src_offset > DISPLAY_DMA2D_MAX_OFFSET) {
        return false;
    }
    if (opa == 0U) {
        return true;
    }
    src_bpp = (src_format == DISPLAY_DMA2D_FMT_ARGB8888) ? 4U : 2U;
    if (!dma2d_compute_span_bytes(src_stride_px, width, height, src_bpp, &src_span) ||
        !dma2d_compute_span_bytes(dst_stride_px, width, height, sizeof(uint16_t), &dst_span)) {
        return false;
    }
    src_addr = (uint32_t)(uintptr_t)src;
    dst_addr = (uint32_t)(uintptr_t)dst;
    display_dcache_clean_range(src, src_span);
    display_dcache_clean_range(dst, dst_span);

    blending = (src_format == DISPLAY_DMA2D_FMT_ARGB8888) || (opa < 253U);
    dma2d.Init.Mode = blending ? DMA2D_M2M_BLEND : DMA2D_M2M;
    dma2d.Init.ColorMode = DMA2D_OUTPUT_RGB565;
    dma2d.Init.OutputOffset = dst_offset;
    if (HAL_DMA2D_Init(&dma2d) != HAL_OK) {
        diagnostics.dma2d_errors++;
        return false;
    }

    dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputOffset = src_offset;
    if (src_format == DISPLAY_DMA2D_FMT_RGB565) {
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputColorMode = DMA2D_INPUT_RGB565;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].AlphaMode =
            (opa >= 253U) ? DMA2D_NO_MODIF_ALPHA : DMA2D_REPLACE_ALPHA;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputAlpha = (opa >= 253U) ? 0xFFU : (uint32_t)opa;
    } else {
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputColorMode = DMA2D_INPUT_ARGB8888;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].AlphaMode =
            (opa >= 253U) ? DMA2D_NO_MODIF_ALPHA : DMA2D_COMBINE_ALPHA;
        dma2d.LayerCfg[DMA2D_FOREGROUND_LAYER].InputAlpha = (opa >= 253U) ? 0xFFU : (uint32_t)opa;
    }
    if (HAL_DMA2D_ConfigLayer(&dma2d, DMA2D_FOREGROUND_LAYER) != HAL_OK) {
        diagnostics.dma2d_errors++;
        return false;
    }

    if (blending) {
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputOffset = dst_offset;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputColorMode = DMA2D_INPUT_RGB565;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].AlphaMode = DMA2D_NO_MODIF_ALPHA;
        dma2d.LayerCfg[DMA2D_BACKGROUND_LAYER].InputAlpha = 0xFFU;
        if (HAL_DMA2D_ConfigLayer(&dma2d, DMA2D_BACKGROUND_LAYER) != HAL_OK) {
            diagnostics.dma2d_errors++;
            return false;
        }
        ok = dma2d_execute(true, src_addr, dst_addr, dst_addr, width, height);
    } else {
        ok = dma2d_execute(false, src_addr, 0U, dst_addr, width, height);
    }
    display_dcache_invalidate_range(dst, dst_span);
    return ok;
}

static void copy_rect_rgb565(uint16_t *dst_fb, const uint16_t *src_fb,
                             int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    uint32_t w = (uint32_t)(x2 - x1 + 1);
    uint32_t h = (uint32_t)(y2 - y1 + 1);
    size_t offset = (size_t)y1 * DISPLAY_WIDTH + (size_t)x1;
    if (!display_dma2d_blit_to_rgb565(dst_fb + offset, DISPLAY_WIDTH,
                                      src_fb + offset, DISPLAY_WIDTH,
                                      DISPLAY_DMA2D_FMT_RGB565, w, h, 255U)) {
        size_t row_bytes = (size_t)w * sizeof(uint16_t);
        int32_t y;
        for (y = y1; y <= y2; ++y) {
            size_t row_offset = (size_t)y * DISPLAY_WIDTH + (size_t)x1;
            memcpy(dst_fb + row_offset, src_fb + row_offset, row_bytes);
        }
    }
}

static bool reload_and_wait_vsync(void)
{
    HAL_StatusTypeDef result;
    uint32_t mask;
    if (task_sync && valid_sync_context()) {
        uint32_t matched = 0U;
        OsResult wait_res;
        mask = __get_PRIMASK();
        __disable_irq();
        __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
        __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
        __set_PRIMASK(mask);

        (void)os_event_clear(&sync_events, DISP_EVT_VSYNC);

        mask = __get_PRIMASK();
        __disable_irq();
        __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
        __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
        result = HAL_LTDC_Reload(&lcd, LTDC_RELOAD_VERTICAL_BLANKING);
        if (result != HAL_OK) {
            __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
            __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
        }
        __set_PRIMASK(mask);
        if (result != HAL_OK) {
            return failed(4U, result);
        }
        diagnostics.vsync_waits++;
        wait_res = os_event_wait(&sync_events, DISP_EVT_VSYNC, OS_EVENT_ANY,
                                 true, DISPLAY_VSYNC_TIMEOUT_MS, &matched);
        if (wait_res != OS_SUCCESS || (matched & DISP_EVT_VSYNC) == 0U) {
            mask = __get_PRIMASK();
            __disable_irq();
            __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
            __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
            __HAL_LTDC_RELOAD_IMMEDIATE_CONFIG(&lcd);
            __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
            __set_PRIMASK(mask);
            diagnostics.vsync_timeouts++;
        }
        return true;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
    __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
    result = HAL_LTDC_Reload(&lcd, LTDC_RELOAD_IMMEDIATE);
    __HAL_LTDC_DISABLE_IT(&lcd, LTDC_IT_RR);
    __HAL_LTDC_CLEAR_FLAG(&lcd, LTDC_FLAG_RR);
    __set_PRIMASK(mask);
    if (result != HAL_OK) {
        return failed(4U, result);
    }
    return true;
}

bool display_flush_ex(int32_t x1, int32_t y1, int32_t x2, int32_t y2,
                      const uint16_t *pixels, bool is_last)
{
    uint16_t *dst_fb;
    const uint16_t *src_fb;
    int32_t phys_x1;
    int32_t phys_x2;
    int32_t phys_y1;
    int32_t phys_y2;
    int32_t row;
    size_t width;
    if (!ready || pixels == NULL || x1 < 0 || y1 < 0 || x2 < x1 || y2 < y1 ||
        x2 >= (int32_t)DISPLAY_WIDTH || y2 >= (int32_t)DISPLAY_HEIGHT) {
        return failed(4U, HAL_ERROR);
    }
    dst_fb = (uint16_t *)(uintptr_t)fb_address(back_fb);
    src_fb = (const uint16_t *)(uintptr_t)fb_address(front_fb);
    /* 180-degree rotation maps logical rect to physical coordinates so prev_dirty sync stays linear. */
    phys_x1 = (int32_t)(DISPLAY_WIDTH - 1U) - x2;
    phys_x2 = (int32_t)(DISPLAY_WIDTH - 1U) - x1;
    phys_y1 = (int32_t)(DISPLAY_HEIGHT - 1U) - y2;
    phys_y2 = (int32_t)(DISPLAY_HEIGHT - 1U) - y1;
    if (!frame_started) {
        frame_started = true;
        curr_dirty.valid = false;
        if (prev_dirty.valid) {
            copy_rect_rgb565(dst_fb, src_fb,
                             prev_dirty.x1, prev_dirty.y1,
                             prev_dirty.x2, prev_dirty.y2);
        }
    }
    width = (size_t)(x2 - x1 + 1);
    for (row = y2; row >= y1; --row) {
        const uint16_t *src = pixels + (size_t)(row - y1) * width;
        size_t phys_row = (size_t)(DISPLAY_HEIGHT - 1U) - (size_t)row;
        uint16_t *dst = dst_fb + phys_row * DISPLAY_WIDTH + (size_t)phys_x1;
        size_t rem = width;
        const uint16_t *src_rev = src + width;

        /* Align destination to 32 bits so Cortex-M7 bursts 2 RGB565 pixels per FMC write. */
        if (rem != 0U && (((uintptr_t)dst & 2U) != 0U)) {
            *dst++ = *--src_rev;
            rem--;
        }
        {
            uint32_t *dst32 = (uint32_t *)(void *)dst;
            while (rem >= 8U) {
                uint32_t p0 = (uint32_t)src_rev[-1] | ((uint32_t)src_rev[-2] << 16U);
                uint32_t p1 = (uint32_t)src_rev[-3] | ((uint32_t)src_rev[-4] << 16U);
                uint32_t p2 = (uint32_t)src_rev[-5] | ((uint32_t)src_rev[-6] << 16U);
                uint32_t p3 = (uint32_t)src_rev[-7] | ((uint32_t)src_rev[-8] << 16U);
                dst32[0] = p0;
                dst32[1] = p1;
                dst32[2] = p2;
                dst32[3] = p3;
                dst32 += 4;
                src_rev -= 8;
                rem -= 8U;
            }
            while (rem >= 2U) {
                *dst32++ = (uint32_t)src_rev[-1] | ((uint32_t)src_rev[-2] << 16U);
                src_rev -= 2;
                rem -= 2U;
            }
            dst = (uint16_t *)(void *)dst32;
        }
        if (rem != 0U) {
            *dst = *--src_rev;
        }
    }
    if (!curr_dirty.valid) {
        curr_dirty.x1 = phys_x1;
        curr_dirty.y1 = phys_y1;
        curr_dirty.x2 = phys_x2;
        curr_dirty.y2 = phys_y2;
        curr_dirty.valid = true;
    } else {
        if (phys_x1 < curr_dirty.x1) {
            curr_dirty.x1 = phys_x1;
        }
        if (phys_y1 < curr_dirty.y1) {
            curr_dirty.y1 = phys_y1;
        }
        if (phys_x2 > curr_dirty.x2) {
            curr_dirty.x2 = phys_x2;
        }
        if (phys_y2 > curr_dirty.y2) {
            curr_dirty.y2 = phys_y2;
        }
    }
    if (is_last) {
        HAL_StatusTypeDef result = HAL_LTDC_SetAddress_NoReload(&lcd, fb_address(back_fb), 0U);
        if (result != HAL_OK) {
            return failed(4U, result);
        }
        if (!reload_and_wait_vsync()) {
            return false;
        }
        front_fb = back_fb;
        back_fb = 1U - front_fb;
        diagnostics.active_fb = front_fb;
        prev_dirty = curr_dirty;
        curr_dirty.valid = false;
        frame_started = false;
    }
    return true;
}

bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels)
{
    return display_flush_ex(x1, y1, x2, y2, pixels, true);
}

uint16_t *display_framebuffer(uint32_t index)
{
    if (!ready || index > 1U) {
        return NULL;
    }
    return (uint16_t *)(uintptr_t)fb_address(index);
}

bool display_present_framebuffer(uint32_t index)
{
    HAL_StatusTypeDef result;
    if (!ready || index > 1U) {
        return failed(4U, HAL_ERROR);
    }
    result = HAL_LTDC_SetAddress_NoReload(&lcd, fb_address(index), 0U);
    if (result != HAL_OK) {
        return failed(4U, result);
    }
    if (!reload_and_wait_vsync()) {
        return false;
    }
    front_fb = index;
    back_fb = 1U - front_fb;
    diagnostics.active_fb = front_fb;
    prev_dirty.valid = false;
    curr_dirty.valid = false;
    frame_started = false;
    return true;
}

bool display_set_alpha(uint8_t alpha)
{
    HAL_StatusTypeDef result;
    if (!ready) {
        return false;
    }
    result = HAL_LTDC_SetAlpha_NoReload(&lcd, alpha, 0U);
    if (result != HAL_OK) {
        return failed(4U, result);
    }
    if (!reload_and_wait_vsync()) {
        return false;
    }
    diagnostics.layer0_alpha = alpha;
    return true;
}

uint16_t *display_hud_buffer(void)
{
    return hud_fb;
}

bool display_hud_show(uint16_t y_pos, uint8_t alpha)
{
    LTDC_LayerCfgTypeDef layer = {0};
    HAL_StatusTypeDef result;
    uint32_t phys_y0;
    uint32_t phys_y1;
    if (!ready || y_pos > (DISPLAY_HEIGHT - DISPLAY_HUD_HEIGHT)) {
        return false;
    }
    display_dcache_clean_range(hud_fb, sizeof hud_fb);
    phys_y0 = (DISPLAY_HEIGHT - DISPLAY_HUD_HEIGHT) - (uint32_t)y_pos;
    phys_y1 = DISPLAY_HEIGHT - (uint32_t)y_pos;
    layer.WindowX0 = 0U;
    layer.WindowX1 = DISPLAY_WIDTH;
    layer.WindowY0 = phys_y0;
    layer.WindowY1 = phys_y1;
    layer.PixelFormat = LTDC_PIXEL_FORMAT_RGB565;
    layer.FBStartAdress = (uint32_t)(uintptr_t)hud_fb;
    layer.Alpha = alpha;
    layer.Alpha0 = 0U;
    layer.Backcolor.Red = 0U;
    layer.Backcolor.Green = 0U;
    layer.Backcolor.Blue = 0U;
    layer.BlendingFactor1 = LTDC_BLENDING_FACTOR1_PAxCA;
    layer.BlendingFactor2 = LTDC_BLENDING_FACTOR2_PAxCA;
    layer.ImageWidth = DISPLAY_HUD_WIDTH;
    layer.ImageHeight = DISPLAY_HUD_HEIGHT;
    result = HAL_LTDC_ConfigLayer_NoReload(&lcd, &layer, 1U);
    if (result != HAL_OK) {
        return failed(4U, result);
    }
    if (!reload_and_wait_vsync()) {
        return false;
    }
    hud_visible = true;
    diagnostics.hud_visible = true;
    return true;
}

void display_hud_hide(void)
{
    if (!ready) {
        return;
    }
    __HAL_LTDC_LAYER_DISABLE(&lcd, 1U);
    if (hud_visible) {
        (void)reload_and_wait_vsync();
        hud_visible = false;
        diagnostics.hud_visible = false;
    }
}

bool display_touch(DisplayTouch *touch)
{
    uint8_t packet[14];
    if (!ready || !control_bus_read(0x70U, 0x01U, CONTROL_BUS_REG8, packet, sizeof packet) ||
        !display_decode_touch_ex(packet, touch)) {
        diagnostics.touch_errors++;
        if (touch != NULL) {
            memset(touch, 0, sizeof *touch);
        }
        return false;
    }
    return true;
}

const uint8_t *display_font_memory(size_t *capacity)
{
    assert(capacity != NULL);
    *capacity = font_mapped ? DISPLAY_QSPI_FONT_BYTES : 0U;
    return font_mapped ? (const uint8_t *)0x90000000U : NULL;
}

static bool bkpsram_span_valid(uint32_t offset_bytes, const void *words, size_t word_count)
{
    return bkpsram_ready &&
           words != NULL &&
           word_count != 0U &&
           ((uintptr_t)words & 3U) == 0U &&
           (offset_bytes & 3U) == 0U &&
           offset_bytes <= DISPLAY_BKPSRAM_BYTES &&
           word_count <= (size_t)((DISPLAY_BKPSRAM_BYTES - offset_bytes) / sizeof(uint32_t));
}

bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count)
{
    const volatile uint32_t *src;
    size_t i;
    if (!bkpsram_span_valid(offset_bytes, words, word_count)) {
        return false;
    }
    src = (const volatile uint32_t *)BKPSRAM_BASE + (offset_bytes / sizeof(uint32_t));
    for (i = 0U; i < word_count; ++i) {
        words[i] = src[i];
    }
    return true;
}

bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count)
{
    volatile uint32_t *dst;
    size_t i;
    if (!bkpsram_span_valid(offset_bytes, words, word_count)) {
        return false;
    }
    dst = (volatile uint32_t *)BKPSRAM_BASE + (offset_bytes / sizeof(uint32_t));
    for (i = 0U; i < word_count; ++i) {
        dst[i] = words[i];
    }
    __DSB();
    return true;
}

static bool qspi_span_in_range(uint32_t offset, size_t bytes, uint32_t base, uint32_t length)
{
    uint32_t end = base + length;
    return bytes != 0U &&
           offset >= base &&
           offset < end &&
           bytes <= (size_t)(end - offset);
}

static bool qspi_journal_span_valid(uint32_t offset, size_t bytes)
{
    return qspi_span_in_range(offset, bytes,
                              DISPLAY_QSPI_JOURNAL_BASE, DISPLAY_QSPI_JOURNAL_BYTES);
}

static bool qspi_ota_span_valid(uint32_t offset, size_t bytes)
{
    return qspi_span_in_range(offset, bytes,
                              DISPLAY_QSPI_OTA_DWL_BASE, DISPLAY_QSPI_OTA_DWL_BYTES) ||
           qspi_span_in_range(offset, bytes,
                              DISPLAY_QSPI_OTA_RECEIPT_BASE, DISPLAY_QSPI_OTA_RECEIPT_BYTES);
}

static bool qspi_lock(void)
{
    if (!qspi_mutex_ready) {
        return true;
    }
    return os_mutex_lock(&qspi_mutex, OS_WAIT_FOREVER) == OS_SUCCESS;
}

static void qspi_unlock(void)
{
    if (qspi_mutex_ready) {
        (void)os_mutex_unlock(&qspi_mutex);
    }
}

static void init_jedec_cmd(QSPI_CommandTypeDef *cmd, uint32_t instruction)
{
    memset(cmd, 0, sizeof *cmd);
    cmd->InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd->Instruction = instruction;
    cmd->AddressMode = QSPI_ADDRESS_NONE;
    cmd->AlternateByteMode = QSPI_ALTERNATE_BYTES_NONE;
    cmd->DataMode = QSPI_DATA_NONE;
    cmd->DummyCycles = 0U;
    cmd->DdrMode = QSPI_DDR_MODE_DISABLE;
    cmd->DdrHoldHalfCycle = QSPI_DDR_HHC_ANALOG_DELAY;
    cmd->SIOOMode = QSPI_SIOO_INST_EVERY_CMD;
}

static void leave_qspi_indirect(void)
{
    if (QSPIHandle.Instance != NULL) {
        if ((QSPIHandle.State != HAL_QSPI_STATE_READY) ||
            (__HAL_QSPI_GET_FLAG(&QSPIHandle, QSPI_FLAG_BUSY) != RESET)) {
            QSPIHandle.State = HAL_QSPI_STATE_BUSY;
            (void)HAL_QSPI_Abort(&QSPIHandle);
        }
        CLEAR_BIT(QUADSPI->CCR, QUADSPI_CCR_FMODE);
        QSPIHandle.State = HAL_QSPI_STATE_READY;
        QSPIHandle.Lock = HAL_UNLOCKED;
        if (__HAL_QSPI_GET_FLAG(&QSPIHandle, QSPI_FLAG_BUSY) == RESET) {
            MODIFY_REG(QUADSPI->CR, QUADSPI_CR_PRESCALER,
                       ((QSPIHandle.Init.ClockPrescaler & 0xFFU) << QUADSPI_CR_PRESCALER_Pos));
        }
    }
    if (BSP_QSPI_EnableMemoryMappedMode() == QSPI_OK) {
        allow_memory(MPU_REGION_NUMBER6, 0x90000000U, MPU_REGION_SIZE_16MB,
                     MPU_REGION_PRIV_RO_URO, MPU_TEX_LEVEL0,
                     MPU_ACCESS_CACHEABLE, MPU_ACCESS_NOT_BUFFERABLE,
                     MPU_ACCESS_NOT_SHAREABLE);
        font_mapped = true;
    } else {
        font_mapped = false;
    }
}

static bool enter_qspi_indirect(void)
{
    MPU_Region_InitTypeDef region = {0};
    if (!ready || diagnostics.qspi_error != QSPI_OK || QSPIHandle.Instance == NULL) {
        return false;
    }
    font_mapped = false;
    region.Number = MPU_REGION_NUMBER6;
    region.Size = MPU_REGION_SIZE_16MB;
    region.Enable = MPU_REGION_DISABLE;
    __DSB();
    HAL_MPU_ConfigRegion(&region);
    __DSB();
    __ISB();
    if (((uint32_t)QSPIHandle.State & 0x2U) == 0U) {
        QSPIHandle.State = HAL_QSPI_STATE_BUSY;
    }
    if (HAL_QSPI_Abort(&QSPIHandle) != HAL_OK ||
        __HAL_QSPI_GET_FLAG(&QSPIHandle, QSPI_FLAG_BUSY) != RESET) {
        leave_qspi_indirect();
        return false;
    }
    CLEAR_BIT(QUADSPI->CCR, QUADSPI_CCR_FMODE);
    MODIFY_REG(QUADSPI->CR, QUADSPI_CR_PRESCALER,
               (DISPLAY_QSPI_INDIRECT_PRESCALER << QUADSPI_CR_PRESCALER_Pos));
    QSPIHandle.State = HAL_QSPI_STATE_READY;
    QSPIHandle.Lock = HAL_UNLOCKED;
    return true;
}

static bool qspi_write_enable(void)
{
    QSPI_CommandTypeDef cmd;
    init_jedec_cmd(&cmd, JEDEC_CMD_WRITE_ENABLE);
    return HAL_QSPI_Command(&QSPIHandle, &cmd, DISPLAY_QSPI_CMD_TIMEOUT_MS) == HAL_OK;
}

static bool qspi_wait_wip_clear(uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();
    for (;;) {
        QSPI_CommandTypeDef cmd;
        uint8_t status = JEDEC_SR_WIP;
        bool expired = (uint32_t)(HAL_GetTick() - start) >= timeout_ms;
        init_jedec_cmd(&cmd, JEDEC_CMD_READ_STATUS_REG);
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = 1U;
        if (HAL_QSPI_Command(&QSPIHandle, &cmd, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Receive(&QSPIHandle, &status, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
            return false;
        }
        if ((status & JEDEC_SR_WIP) == 0U) {
            return true;
        }
        if (expired) {
            return false;
        }
    }
}

static bool qspi_read_unlocked(uint32_t offset, uint8_t *data, size_t bytes)
{
    uint32_t addr = offset;
    uint8_t *cursor = data;
    size_t remaining = bytes;
    bool ok = true;
    if (!enter_qspi_indirect()) {
        return false;
    }
    while (remaining > 0U) {
        QSPI_CommandTypeDef cmd;
        uint32_t chunk = remaining < (size_t)DISPLAY_QSPI_READ_CHUNK_BYTES
                             ? (uint32_t)remaining
                             : DISPLAY_QSPI_READ_CHUNK_BYTES;
        init_jedec_cmd(&cmd, JEDEC_CMD_READ_DATA);
        cmd.AddressMode = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize = QSPI_ADDRESS_24_BITS;
        cmd.Address = addr;
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = chunk;
        if (HAL_QSPI_Command(&QSPIHandle, &cmd, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Receive(&QSPIHandle, cursor, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
            ok = false;
            break;
        }
        addr += chunk;
        cursor += chunk;
        remaining -= chunk;
    }
    leave_qspi_indirect();
    return ok;
}

static bool qspi_erase_4k_unlocked(uint32_t offset)
{
    QSPI_CommandTypeDef cmd;
    bool ok = false;
    if (!enter_qspi_indirect()) {
        return false;
    }
    if (qspi_write_enable()) {
        init_jedec_cmd(&cmd, JEDEC_CMD_SUBSECTOR_ERASE_4K);
        cmd.AddressMode = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize = QSPI_ADDRESS_24_BITS;
        cmd.Address = offset;
        if (HAL_QSPI_Command(&QSPIHandle, &cmd, DISPLAY_QSPI_CMD_TIMEOUT_MS) == HAL_OK) {
            ok = qspi_wait_wip_clear(DISPLAY_QSPI_ERASE_TIMEOUT_MS);
        }
    }
    leave_qspi_indirect();
    return ok;
}

static bool qspi_write_unlocked(uint32_t offset, const uint8_t *data, size_t bytes)
{
    uint32_t addr = offset;
    const uint8_t *cursor = data;
    size_t remaining = bytes;
    bool ok = true;
    if (!enter_qspi_indirect()) {
        return false;
    }
    while (remaining > 0U) {
        QSPI_CommandTypeDef cmd;
        uint32_t page_rem = DISPLAY_QSPI_PAGE_BYTES - (addr & (DISPLAY_QSPI_PAGE_BYTES - 1U));
        uint32_t chunk = remaining < (size_t)page_rem ? (uint32_t)remaining : page_rem;
        if (!qspi_write_enable()) {
            ok = false;
            break;
        }
        init_jedec_cmd(&cmd, JEDEC_CMD_PAGE_PROGRAM);
        cmd.AddressMode = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize = QSPI_ADDRESS_24_BITS;
        cmd.Address = addr;
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = chunk;
        if (HAL_QSPI_Command(&QSPIHandle, &cmd, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Transmit(&QSPIHandle, (uint8_t *)(uintptr_t)cursor, DISPLAY_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            !qspi_wait_wip_clear(DISPLAY_QSPI_PROG_TIMEOUT_MS)) {
            ok = false;
            break;
        }
        addr += chunk;
        cursor += chunk;
        remaining -= chunk;
    }
    leave_qspi_indirect();
    return ok;
}

bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    bool ok;
    if (data == NULL || !qspi_journal_span_valid(offset, bytes)) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = qspi_read_unlocked(offset, data, bytes);
    qspi_unlock();
    return ok;
}

bool display_qspi_erase_4k(uint32_t offset)
{
    bool ok;
    if ((offset & 0xFFFU) != 0U || !qspi_journal_span_valid(offset, 4096U)) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = qspi_erase_4k_unlocked(offset);
    qspi_unlock();
    return ok;
}

bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    bool ok;
    if (data == NULL || !qspi_journal_span_valid(offset, bytes)) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = qspi_write_unlocked(offset, data, bytes);
    qspi_unlock();
    return ok;
}

void display_qspi_set_ota_quiesced(bool quiesced)
{
    uint32_t mask;
    if (qspi_mutex_ready && valid_sync_context()) {
        if (os_mutex_lock(&qspi_mutex, OS_WAIT_FOREVER) == OS_SUCCESS) {
            ota_quiesced = quiesced;
            (void)os_mutex_unlock(&qspi_mutex);
            return;
        }
    }
    mask = __get_PRIMASK();
    __disable_irq();
    ota_quiesced = quiesced;
    __set_PRIMASK(mask);
}

bool display_qspi_ota_quiesced(void)
{
    return ota_quiesced;
}

bool display_qspi_ota_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    bool ok;
    if (data == NULL || !qspi_ota_span_valid(offset, bytes) || !ota_quiesced) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = ota_quiesced && qspi_read_unlocked(offset, data, bytes);
    qspi_unlock();
    return ok;
}

bool display_qspi_ota_erase_4k(uint32_t offset)
{
    bool ok;
    if ((offset & 0xFFFU) != 0U || !qspi_ota_span_valid(offset, 4096U) || !ota_quiesced) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = ota_quiesced && qspi_erase_4k_unlocked(offset);
    qspi_unlock();
    return ok;
}

bool display_qspi_ota_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    bool ok;
    if (data == NULL || !qspi_ota_span_valid(offset, bytes) || !ota_quiesced) {
        return false;
    }
    if (!qspi_lock()) {
        return false;
    }
    ok = ota_quiesced && qspi_write_unlocked(offset, data, bytes);
    qspi_unlock();
    return ok;
}

void display_get_diagnostics(DisplayDiagnostics *snapshot)
{
    assert(snapshot != NULL);
    *snapshot = diagnostics;
}
