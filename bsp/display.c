#include "display.h"
#include <assert.h>
#include <string.h>
#include "boot_splash.h"
#include "control_bus.h"
#include "stm32f7xx_hal.h"
#include "stm32746g_discovery_sdram.h"
#include "stm32746g_discovery_qspi.h"
#include "rk043fn48h.h"

static LTDC_HandleTypeDef lcd;
static SDRAM_HandleTypeDef sdram;
static volatile DisplayDiagnostics diagnostics;
static bool ready;
static bool font_mapped;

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

bool display_init(void)
{
    RCC_PeriphCLKInitTypeDef clocks = {0};
    LTDC_LayerCfgTypeDef layer = {0};
    HAL_StatusTypeDef result;
    uint8_t identity = 0;
    uint8_t polling = 0;
    uint32_t attempt;
    ready = false;
    font_mapped = false;
    diagnostics.touch_identity = 0;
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
    lcd_pins();
    result = HAL_LTDC_Init(&lcd);
    if (result != HAL_OK) {
        return failed(2, result);
    }
    boot_splash_render_screen((uint16_t *)0xC0000000U, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    layer.WindowX1 = DISPLAY_WIDTH;
    layer.WindowY1 = DISPLAY_HEIGHT;
    layer.PixelFormat = LTDC_PIXEL_FORMAT_RGB565;
    layer.FBStartAdress = 0xC0000000U;
    layer.Alpha = 255;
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

#ifdef TEST_DISPLAY
uint32_t test_display_read_cpsr(const LTDC_TypeDef *instance);
#define DISPLAY_READ_CPSR(instance) test_display_read_cpsr(instance)
#else
#define DISPLAY_READ_CPSR(instance) ((instance)->CPSR)
#endif

bool display_flush(int32_t x1, int32_t y1, int32_t x2, int32_t y2, const uint16_t *pixels)
{
    uint16_t *framebuffer = (uint16_t *)0xC0000000U;
    uint32_t active_top = RK043FN48H_VSYNC + RK043FN48H_VBP;
    uint32_t first_line;
    uint32_t last_line;
    uint32_t guard = 65536U;
    int32_t row;
    size_t width;
    if (!ready || pixels == NULL || x1 < 0 || y1 < 0 || x2 < x1 || y2 < y1 ||
        x2 >= (int32_t)DISPLAY_WIDTH || y2 >= (int32_t)DISPLAY_HEIGHT) {
        return failed(4, HAL_ERROR);
    }
    first_line = active_top + (uint32_t)y1 > 6U ? active_top + (uint32_t)y1 - 6U : 0U;
    last_line = active_top + (uint32_t)y2;
    /* Avoid writing rows currently being scanned out by LTDC to prevent horizontal tearing. */
    while (guard != 0U) {
        uint32_t line = DISPLAY_READ_CPSR(lcd.Instance) & LTDC_CPSR_CYPOS_Msk;
        if (line < first_line || line > last_line) {
            break;
        }
        --guard;
    }
    width = (size_t)(x2 - x1 + 1);
    for (row = y1; row <= y2; ++row) {
        memcpy(framebuffer + (size_t)row * DISPLAY_WIDTH + (size_t)x1, pixels, width * sizeof *pixels);
        pixels += width;
    }
    return true;
}

bool display_touch(DisplayTouch *touch)
{
    uint8_t packet[5];
    if (!ready || !control_bus_read(0x70U, 0x02U, CONTROL_BUS_REG8, packet, sizeof packet) ||
        !display_decode_touch(packet, touch)) {
        diagnostics.touch_errors++;
        if (touch != NULL) {
            touch->pressed = false;
        }
        return false;
    }
    return true;
}

const uint8_t *display_font_memory(size_t *capacity)
{
    assert(capacity != NULL);
    *capacity = font_mapped ? 0x1000000U : 0U;
    return font_mapped ? (const uint8_t *)0x90000000U : NULL;
}

void display_get_diagnostics(DisplayDiagnostics *snapshot)
{
    assert(snapshot != NULL);
    *snapshot = diagnostics;
}
