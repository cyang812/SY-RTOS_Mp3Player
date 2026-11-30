#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "control_bus.h"
#include "boot_splash.h"
#include "display.h"
#include "stm32f7xx_hal.h"
#include "stm32746g_discovery_qspi.h"
#include "stm32746g_discovery_sdram.h"

TestCoreControl test_core;
FMC_Bank1_TypeDef test_fmc_bank1;
LTDC_TypeDef test_ltdc;
static uint32_t cpsr_reads;
static bool advance_cpsr_on_read;

uint32_t test_display_read_cpsr(const LTDC_TypeDef *instance)
{
    assert(instance == LTDC);
    cpsr_reads++;
    if (advance_cpsr_on_read) {
        test_ltdc.CPSR++;
    }
    return test_ltdc.CPSR;
}
static MPU_Region_InitTypeDef regions[8];
static bool mpu_enabled;
static bool mpu_disabled_while_dcache_active;
static bool dma_region_dropped;
static bool region5_before_region4;
static bool sdram_ready;
static bool qspi_ready;
static bool external_bus_stalled;
static uint8_t qspi_result = QSPI_OK;
static HAL_StatusTypeDef sdram_result = HAL_OK;
static uint32_t commands;
static uint32_t ticks;
static uint32_t touch_startup_ms;
static uint32_t touch_ready_at;
static uint32_t identity_reads;
static uint32_t polling_writes;
static uint8_t touch_identity = 0x51U;
static bool first_identity_unstable;
static bool splash_present_before_backlight;

static const MPU_Region_InitTypeDef *region_at(uint32_t address)
{
    const MPU_Region_InitTypeDef *found = NULL;
    size_t index;
    if (!mpu_enabled) {
        return NULL;
    }
    for (index = 0; index < sizeof regions / sizeof regions[0]; ++index) {
        const MPU_Region_InitTypeDef *region = &regions[index];
        uint64_t bytes = UINT64_C(1) << (region->Size + 1U);
        if (region->Enable == MPU_REGION_ENABLE && address >= region->BaseAddress &&
            (uint64_t)address - region->BaseAddress < bytes) {
            found = region;
        }
    }
    return found;
}

static bool normal_read(uint32_t address)
{
    const MPU_Region_InitTypeDef *region = region_at(address);
    if (region != NULL) {
        return region->AccessPermission != MPU_REGION_NO_ACCESS &&
               (region->TypeExtField == MPU_TEX_LEVEL1 ||
                region->IsCacheable == MPU_ACCESS_CACHEABLE);
    }
    return address >= 0x60000000U && address < 0xA0000000U;
}

static bool dma_region_protected(void)
{
    const MPU_Region_InitTypeDef *region = region_at(0x2004C000U);
    return region != NULL &&
           region->Number == MPU_REGION_NUMBER3 &&
           region->BaseAddress == 0x2004C000U &&
           region->Size == MPU_REGION_SIZE_16KB &&
           region->SubRegionDisable == 0U &&
           region->AccessPermission == MPU_REGION_FULL_ACCESS &&
           region->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE &&
           region->TypeExtField == MPU_TEX_LEVEL1 &&
           region->IsCacheable == MPU_ACCESS_NOT_CACHEABLE &&
           region->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE &&
           region->IsShareable == MPU_ACCESS_SHAREABLE &&
           region_at(0x20050000U) == NULL;
}

static void speculative_read(uint32_t address)
{
    if (normal_read(address) &&
        ((!sdram_ready && address == 0xC0000000U) ||
         (!qspi_ready && address >= 0x90000000U && address < 0xA0000000U) ||
         (address >= 0x60000000U && address < 0x80000000U &&
          (test_fmc_bank1.BTCR[0] & FMC_BCR1_MBKEN) != 0U))) {
        external_bus_stalled = true;
    }
}

void HAL_MPU_Disable(void)
{
    if ((test_core.CCR & SCB_CCR_DC_Msk) != 0U && mpu_enabled) {
        mpu_disabled_while_dcache_active = true;
    }
    mpu_enabled = false;
}

void HAL_MPU_ConfigRegion(MPU_Region_InitTypeDef *region)
{
    bool had_dma = mpu_enabled && dma_region_protected();
    assert(region->Number < sizeof regions / sizeof regions[0]);
    assert(IS_MPU_REGION_SIZE(region->Size));
    if (region->Number == MPU_REGION_NUMBER4 && region->Enable == MPU_REGION_ENABLE) {
        region5_before_region4 = sdram_ready &&
                                 regions[MPU_REGION_NUMBER5].Enable == MPU_REGION_ENABLE;
    }
    regions[region->Number] = *region;
    if (had_dma && !dma_region_protected()) {
        dma_region_dropped = true;
    }
}

void HAL_MPU_Enable(uint32_t control)
{
    assert(control == MPU_PRIVILEGED_DEFAULT);
    mpu_enabled = true;
    speculative_read(0xC0000000U);
    speculative_read(0x90000000U);
}

bool control_bus_init(void)
{
    return true;
}

bool control_bus_read(uint16_t address, uint16_t reg, ControlBusRegister width,
                      uint8_t *data, uint16_t count)
{
    assert(address == 0x70U && width == CONTROL_BUS_REG8);
    if (reg == 0xA8U) {
        assert(count == 1U);
        identity_reads++;
        *data = ticks < touch_ready_at || (first_identity_unstable && identity_reads == 1U) ?
                0U : touch_identity;
    } else {
        static const uint8_t touch[] = {1, 0, 32, 0, 48};
        assert(reg == 2U && count == sizeof touch);
        memcpy(data, touch, sizeof touch);
    }
    return !external_bus_stalled;
}

bool control_bus_write(uint16_t address, uint16_t reg, ControlBusRegister width,
                       uint8_t *data, uint16_t count)
{
    assert(address == 0x70U && reg == 0xA4U && width == CONTROL_BUS_REG8 &&
           count == 1U && *data == 0U);
    polling_writes++;
    return !external_bus_stalled;
}

void BSP_SDRAM_MspInit(SDRAM_HandleTypeDef *handle, void *context)
{
    assert(handle->Instance == FMC_SDRAM_DEVICE && context == NULL);
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    assert(irq == SDRAM_DMAx_IRQn);
}

HAL_StatusTypeDef HAL_SDRAM_Init(SDRAM_HandleTypeDef *handle, FMC_SDRAM_TimingTypeDef *timing)
{
    assert(handle->Instance == FMC_SDRAM_DEVICE && timing->RCDDelay != 0U);
    speculative_read(0x60000000U);
    return external_bus_stalled ? HAL_TIMEOUT : sdram_result;
}

HAL_StatusTypeDef HAL_SDRAM_SendCommand(SDRAM_HandleTypeDef *handle,
                                      FMC_SDRAM_CommandTypeDef *command, uint32_t timeout)
{
    (void)handle;
    assert(command->CommandTarget == FMC_SDRAM_CMD_TARGET_BANK1 && timeout == 100U);
    commands++;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_SDRAM_ProgramRefreshRate(SDRAM_HandleTypeDef *handle, uint32_t refresh)
{
    (void)handle;
    assert(commands == 4U && refresh != 0U);
    sdram_ready = !external_bus_stalled;
    return sdram_ready ? HAL_OK : HAL_TIMEOUT;
}

void HAL_Delay(uint32_t milliseconds)
{
    assert(milliseconds != 0U);
    ticks += milliseconds;
}

uint32_t HAL_RCC_GetHCLKFreq(void)
{
    return 216000000U;
}

void HAL_RCCEx_GetPeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    memset(clocks, 0, sizeof *clocks);
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    assert(clocks->PeriphClockSelection == RCC_PERIPHCLK_LTDC);
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *pins)
{
    (void)port;
    assert(pins->Pin != 0U);
}

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pins, GPIO_PinState state)
{
    assert(pins != 0U && state == GPIO_PIN_SET);
    if (port == GPIOI && pins == GPIO_PIN_12) {
        const uint16_t *fb = (const uint16_t *)0xC0000000U;
        touch_ready_at = ticks + touch_startup_ms;
        splash_present_before_backlight =
            fb[0] != 0U &&
            fb[86U * DISPLAY_WIDTH + 248U] != fb[0] &&
            fb[206U * DISPLAY_WIDTH + 240U] != fb[0];
    }
}

HAL_StatusTypeDef HAL_LTDC_Init(LTDC_HandleTypeDef *handle)
{
    assert(handle->Instance == LTDC && sdram_ready);
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_ConfigLayer(LTDC_HandleTypeDef *handle,
                                     LTDC_LayerCfgTypeDef *layer, uint32_t index)
{
    (void)handle;
    assert(layer->FBStartAdress == 0xC0000000U && index == 0U);
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

uint8_t BSP_QSPI_Init(void)
{
    return qspi_result;
}

uint8_t BSP_QSPI_EnableMemoryMappedMode(void)
{
    assert(qspi_result == QSPI_OK);
    qspi_ready = true;
    return QSPI_OK;
}

static void seed_early_board_mpu(void)
{
    MPU_Region_InitTypeDef region = {0};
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
    regions[0] = region;
    region.Number = MPU_REGION_NUMBER1;
    region.BaseAddress = 0x80000000U;
    regions[1] = region;
    region.Number = MPU_REGION_NUMBER2;
    region.BaseAddress = 0xC0000000U;
    region.Size = MPU_REGION_SIZE_256MB;
    regions[2] = region;
    region.Number = MPU_REGION_NUMBER3;
    region.BaseAddress = 0x2004C000U;
    region.Size = MPU_REGION_SIZE_16KB;
    region.AccessPermission = MPU_REGION_FULL_ACCESS;
    region.TypeExtField = MPU_TEX_LEVEL1;
    regions[3] = region;
    mpu_enabled = true;
    test_core.CCR = SCB_CCR_DC_Msk;
}

static void reset_external_controller(void)
{
    memset(regions, 0, sizeof regions);
    mpu_enabled = false;
    mpu_disabled_while_dcache_active = false;
    dma_region_dropped = false;
    region5_before_region4 = false;
    sdram_ready = false;
    qspi_ready = false;
    external_bus_stalled = false;
    commands = 0;
    ticks = 0;
    touch_startup_ms = 0;
    touch_ready_at = 0;
    identity_reads = 0;
    polling_writes = 0;
    touch_identity = 0x51U;
    first_identity_unstable = false;
    splash_present_before_backlight = false;
    memset((void *)0xC0000000U, 0, DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t));
    test_fmc_bank1.BTCR[0] = 0x000030DBU;
    seed_early_board_mpu();
}

static void assert_sdram_and_framebuffer_regions(void)
{
    const MPU_Region_InitTypeDef *fb = region_at(0xC0000000U);
    const MPU_Region_InitTypeDef *fb_end = region_at(0xC007FFFFU);
    const MPU_Region_InitTypeDef *pool = region_at(0xC0080000U);
    const MPU_Region_InitTypeDef *bss = region_at(0xC0500000U);

    assert(dma_region_protected());
    assert(!mpu_disabled_while_dcache_active && !dma_region_dropped);
    assert(region5_before_region4);

    assert(fb != NULL && fb_end == fb);
    assert(fb->Number == MPU_REGION_NUMBER5);
    assert(fb->BaseAddress == 0xC0000000U);
    assert(fb->Size == MPU_REGION_SIZE_512KB);
    assert(fb->AccessPermission == MPU_REGION_FULL_ACCESS);
    assert(fb->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(fb->TypeExtField == MPU_TEX_LEVEL1);
    assert(fb->IsCacheable == MPU_ACCESS_NOT_CACHEABLE);
    assert(fb->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(fb->IsShareable == MPU_ACCESS_SHAREABLE);

    assert(pool != NULL && bss == pool);
    assert(pool->Number == MPU_REGION_NUMBER4);
    assert(pool->BaseAddress == 0xC0000000U);
    assert(pool->Size == MPU_REGION_SIZE_8MB);
    assert(pool->AccessPermission == MPU_REGION_FULL_ACCESS);
    assert(pool->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(pool->TypeExtField == MPU_TEX_LEVEL1);
    assert(pool->IsCacheable == MPU_ACCESS_CACHEABLE);
    assert(pool->IsBufferable == MPU_ACCESS_BUFFERABLE);
    assert(pool->IsShareable == MPU_ACCESS_NOT_SHAREABLE);
}

static void assert_qspi_region(void)
{
    const MPU_Region_InitTypeDef *qspi = region_at(0x90000000U);
    assert(qspi != NULL);
    assert(qspi->Number == MPU_REGION_NUMBER6);
    assert(qspi->BaseAddress == 0x90000000U);
    assert(qspi->Size == MPU_REGION_SIZE_16MB);
    assert(qspi->AccessPermission == MPU_REGION_PRIV_RO_URO);
    assert(qspi->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(qspi->TypeExtField == MPU_TEX_LEVEL0);
    assert(qspi->IsCacheable == MPU_ACCESS_CACHEABLE);
    assert(qspi->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(qspi->IsShareable == MPU_ACCESS_NOT_SHAREABLE);
}

static void check_running_display(void)
{
    const uint16_t pixels[] = {0x1234, 0x5678};
    uint16_t tall_strip[46 * 2];
    DisplayTouch touch;
    size_t i;
    speculative_read(0x60000000U);
    speculative_read(0x91000000U);
    assert(!external_bus_stalled);
    test_ltdc.CPSR = 0U;
    advance_cpsr_on_read = false;
    cpsr_reads = 0U;
    assert(display_flush(0, 0, 1, 0, pixels));
    assert(memcmp((const void *)0xC0000000U, pixels, sizeof pixels) == 0);

    /* Active scanline inside [12 + y1 - 6, 12 + y2] waits until beam passes y2. */
    for (i = 0; i < sizeof tall_strip / sizeof tall_strip[0]; ++i) {
        tall_strip[i] = 0x5AD0U;
    }
    test_ltdc.CPSR = 60U;
    advance_cpsr_on_read = true;
    cpsr_reads = 0U;
    assert(display_flush(0, 42, 1, 87, tall_strip));
    assert((test_ltdc.CPSR & LTDC_CPSR_CYPOS_Msk) > 99U && cpsr_reads >= 40U);

    /* Bounded guard prevents hang if LTDC CPSR is stalled inside active band. */
    test_ltdc.CPSR = 60U;
    advance_cpsr_on_read = false;
    cpsr_reads = 0U;
    assert(display_flush(0, 42, 1, 87, tall_strip) && cpsr_reads > 1U);

    assert(display_touch(&touch) && touch.pressed && touch.x == 48U && touch.y == 32U);
}

int main(void)
{
    void *framebuffer = VirtualAlloc((void *)0xC0000000U, 8U * 1024U * 1024U,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    size_t capacity;
    DisplayDiagnostics diagnostics;
    assert(framebuffer == (void *)0xC0000000U);
    reset_external_controller();
    assert(display_init() && !external_bus_stalled && splash_present_before_backlight);
    {
        uint16_t card[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];
        uint16_t spin0[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
        uint16_t spin90[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
        boot_splash_render_vinyl(card, BOOT_SPLASH_COVER_SIZE, 45U, true);
        /* Outer corner matches #101B27 (0x10C4), center label ring is cyan-teal, spindle hole is #101B27. */
        assert(card[0] == 0x10C4U);
        assert(card[48U * BOOT_SPLASH_COVER_SIZE + 48U] == 0x10C4U);
        assert(card[48U * BOOT_SPLASH_COVER_SIZE + 56U] != 0x10C4U);
        boot_splash_render_vinyl(spin0, BOOT_SPLASH_VINYL_SIZE, 0U, false);
        boot_splash_render_vinyl(spin90, BOOT_SPLASH_VINYL_SIZE, 90U, false);
        assert(memcmp(spin0, spin90, sizeof spin0) != 0);
    }
    check_running_display();
    assert_sdram_and_framebuffer_regions();
    assert_qspi_region();
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 16777216U);
    assert(!normal_read(0x60000000U) && !normal_read(0x91000000U));
    assert(normal_read(0xC0000000U) && normal_read(0x90000000U));

    /* Also verify cold MPU state when display_init() runs with MPU initially disabled. */
    memset(regions, 0, sizeof regions);
    mpu_enabled = false;
    test_core.CCR = 0U;
    sdram_ready = false;
    qspi_ready = false;
    commands = 0;
    region5_before_region4 = false;
    assert(display_init() && !external_bus_stalled);
    check_running_display();
    assert_sdram_and_framebuffer_regions();
    assert_qspi_region();

    reset_external_controller();
    touch_startup_ms = 200U;
    assert(display_init());
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.touch_identity == 0x51U);
    check_running_display();
    assert(polling_writes == 1U);

    reset_external_controller();
    touch_startup_ms = 200U;
    first_identity_unstable = true;
    assert(display_init());
    assert(identity_reads == 2U && polling_writes == 1U);
    check_running_display();

    reset_external_controller();
    touch_identity = 0x11U;
    assert(!display_init());
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 3U && diagnostics.touch_identity == 0x11U);
    assert(polling_writes == 0U && identity_reads == 3U);

    reset_external_controller();
    qspi_result = QSPI_ERROR;
    assert(display_init() && !external_bus_stalled);
    assert(display_font_memory(&capacity) == NULL && capacity == 0U);
    assert(!normal_read(0x90000000U));
    assert_sdram_and_framebuffer_regions();
    check_running_display();

    reset_external_controller();
    sdram_result = HAL_TIMEOUT;
    memset((void *)0xC0000000U, 0x5AU, 64U);
    assert(!display_init() && !splash_present_before_backlight);
    assert(((const uint8_t *)0xC0000000U)[0] == 0x5AU);
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 1U && diagnostics.hal_status == HAL_TIMEOUT);
    assert(!normal_read(0xC0000000U));
    assert(dma_region_protected() && !mpu_disabled_while_dcache_active && !dma_region_dropped);
    assert(display_font_memory(&capacity) == NULL && capacity == 0U);
    assert(VirtualFree(framebuffer, 0, MEM_RELEASE));
    puts("PASS: display/touch startup survives reset-state FMC and unavailable QSPI without unsafe speculative access");
    return 0;
}
