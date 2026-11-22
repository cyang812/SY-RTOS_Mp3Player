#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "control_bus.h"
#include "display.h"
#include "stm32f7xx_hal.h"
#include "stm32746g_discovery_qspi.h"
#include "stm32746g_discovery_sdram.h"

TestCoreControl test_core;
FMC_Bank1_TypeDef test_fmc_bank1;
static MPU_Region_InitTypeDef regions[8];
static bool mpu_enabled;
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
               region->TypeExtField == MPU_TEX_LEVEL1;
    }
    return address >= 0x60000000U && address < 0xA0000000U;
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
    mpu_enabled = false;
}

void HAL_MPU_ConfigRegion(MPU_Region_InitTypeDef *region)
{
    assert(region->Number < sizeof regions / sizeof regions[0]);
    regions[region->Number] = *region;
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
        touch_ready_at = ticks + touch_startup_ms;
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

static void reset_external_controller(void)
{
    memset(regions, 0, sizeof regions);
    mpu_enabled = false;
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
    test_fmc_bank1.BTCR[0] = 0x000030DBU;
}

static void check_running_display(void)
{
    const uint16_t pixels[] = {0x1234, 0x5678};
    DisplayTouch touch;
    speculative_read(0x60000000U);
    speculative_read(0x91000000U);
    assert(!external_bus_stalled);
    assert(display_flush(0, 0, 1, 0, pixels));
    assert(memcmp((const void *)0xC0000000U, pixels, sizeof pixels) == 0);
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
    assert(display_init() && !external_bus_stalled);
    check_running_display();
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 16777216U);
    assert(!normal_read(0x60000000U) && !normal_read(0x91000000U));
    assert(normal_read(0xC0000000U) && normal_read(0x90000000U));

    reset_external_controller();
    assert(display_init() && !external_bus_stalled);
    check_running_display();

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
    check_running_display();

    reset_external_controller();
    sdram_result = HAL_TIMEOUT;
    assert(!display_init());
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 1U && diagnostics.hal_status == HAL_TIMEOUT);
    assert(!normal_read(0xC0000000U));
    assert(display_font_memory(&capacity) == NULL && capacity == 0U);
    assert(VirtualFree(framebuffer, 0, MEM_RELEASE));
    puts("PASS: display/touch startup survives reset-state FMC and unavailable QSPI without unsafe speculative access");
    return 0;
}
