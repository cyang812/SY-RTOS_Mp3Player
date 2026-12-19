#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "stm32f7xx_hal.h"

TestCoreControl test_core;
TestMpuControl test_mpu;
TestFpuControl test_fpu;
TestCoreDebug test_core_debug;
TestBoardTrace test_dwt;
RCC_TypeDef test_board_rcc;
PWR_TypeDef test_board_pwr;
GPIO_TypeDef test_board_gpio;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static MPU_Region_InitTypeDef regions[8];
static bool region_configured[8];
static uint32_t dcache_enables;
static uint32_t dcache_disables;
static uint32_t dcache_clean_invalidates;
static uint32_t icache_enables;
static bool mpu_disabled_while_dcache_active;
static bool led_gpio_configured;
static bool button_gpio_configured;
static uint32_t rcc_deinit_calls;

static const void *dma_ptr(uintptr_t address)
{
    return (const void *)address;
}

static void assert_no_access_guard(uint8_t number, uint32_t base, uint8_t size)
{
    const MPU_Region_InitTypeDef *region = &regions[number];
    assert(region_configured[number]);
    assert(region->Enable == MPU_REGION_ENABLE);
    assert(region->Number == number);
    assert(region->BaseAddress == base);
    assert(region->Size == size);
    assert(region->SubRegionDisable == 0U);
    assert(region->AccessPermission == MPU_REGION_NO_ACCESS);
    assert(region->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(region->TypeExtField == MPU_TEX_LEVEL0);
    assert(region->IsCacheable == MPU_ACCESS_NOT_CACHEABLE);
    assert(region->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(region->IsShareable == MPU_ACCESS_SHAREABLE);
}

static void assert_early_mpu_ready(void)
{
    const MPU_Region_InitTypeDef *dma_region = &regions[MPU_REGION_NUMBER3];
    size_t index;

    assert((test_core.CPACR & (0xFUL << 20)) == 0U);
    assert((test_fpu.FPCCR & (FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk)) == 0U);
    assert((test_mpu.CTRL & (MPU_PRIVILEGED_DEFAULT | MPU_CTRL_ENABLE_Msk)) ==
           (MPU_PRIVILEGED_DEFAULT | MPU_CTRL_ENABLE_Msk));

    assert_no_access_guard(MPU_REGION_NUMBER0, 0x60000000U, MPU_REGION_SIZE_512MB);
    assert_no_access_guard(MPU_REGION_NUMBER1, 0x80000000U, MPU_REGION_SIZE_512MB);
    assert_no_access_guard(MPU_REGION_NUMBER2, 0xC0000000U, MPU_REGION_SIZE_256MB);

    assert(region_configured[MPU_REGION_NUMBER3]);
    assert(dma_region->Enable == MPU_REGION_ENABLE);
    assert(dma_region->Number == MPU_REGION_NUMBER3);
    assert(dma_region->BaseAddress == BOARD_DMA_REGION_BASE);
    assert(dma_region->Size == MPU_REGION_SIZE_16KB);
    assert(dma_region->SubRegionDisable == 0U);
    assert(dma_region->AccessPermission == MPU_REGION_FULL_ACCESS);
    assert(dma_region->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(dma_region->TypeExtField == MPU_TEX_LEVEL1);
    assert(dma_region->IsCacheable == MPU_ACCESS_NOT_CACHEABLE);
    assert(dma_region->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(dma_region->IsShareable == MPU_ACCESS_SHAREABLE);

    for (index = MPU_REGION_NUMBER4; index <= MPU_REGION_NUMBER7; ++index) {
        assert(region_configured[index]);
        assert(regions[index].Enable == MPU_REGION_DISABLE);
    }
}

void HAL_MPU_Disable(void)
{
    if ((test_core.CCR & SCB_CCR_DC_Msk) != 0U && (test_mpu.CTRL & MPU_CTRL_ENABLE_Msk) != 0U) {
        mpu_disabled_while_dcache_active = true;
    }
    test_mpu.CTRL = 0U;
}

void HAL_MPU_ConfigRegion(MPU_Region_InitTypeDef *region)
{
    assert(region != NULL && region->Number < sizeof regions / sizeof regions[0]);
    assert(IS_MPU_REGION_SIZE(region->Size));
    regions[region->Number] = *region;
    region_configured[region->Number] = true;
}

void HAL_MPU_Enable(uint32_t control)
{
    assert(control == MPU_PRIVILEGED_DEFAULT);
    test_mpu.CTRL = control | MPU_CTRL_ENABLE_Msk;
}

void SCB_EnableDCache(void)
{
    assert((test_core.CCR & SCB_CCR_DC_Msk) == 0U);
    assert_early_mpu_ready();
    dcache_enables++;
    test_core.CCR |= SCB_CCR_DC_Msk;
    assert(board_dma_buffer_coherent(dma_ptr(0x2004C000U), 16384U));
}

void SCB_DisableDCache(void)
{
    dcache_disables++;
    test_core.CCR &= ~SCB_CCR_DC_Msk;
}

void SCB_CleanInvalidateDCache(void)
{
    assert((test_core.CCR & SCB_CCR_DC_Msk) != 0U);
    assert_early_mpu_ready();
    dcache_clean_invalidates++;
}

void SCB_EnableICache(void)
{
    icache_enables++;
    test_core.CCR |= SCB_CCR_IC_Msk;
}

void test_board_nop(void)
{
    if ((test_dwt.CTRL & DWT_CTRL_CYCCNTENA_Msk) != 0U) {
        test_dwt.CYCCNT++;
    }
}

void test_board_wfi(void)
{
    assert(!"board_fail_stop should not be reached");
    abort();
}

HAL_StatusTypeDef HAL_Init(void)
{
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RCC_DeInit(void)
{
    rcc_deinit_calls++;
    test_board_rcc.CFGR &= ~RCC_CFGR_SWS;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RCC_OscConfig(const RCC_OscInitTypeDef *oscillator)
{
    assert(oscillator != NULL && oscillator->PLL.PLLN == 432U);
    assert((test_board_rcc.CFGR & RCC_CFGR_SWS) == RCC_CFGR_SWS_HSI);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PWREx_EnableOverDrive(void)
{
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RCC_ClockConfig(const RCC_ClkInitTypeDef *clocks, uint32_t latency)
{
    assert(clocks != NULL && latency == FLASH_LATENCY_7);
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *gpio)
{
    assert(port == GPIOI && gpio != NULL);
    if (gpio->Pin == GPIO_PIN_1) {
        assert(gpio->Mode == GPIO_MODE_OUTPUT_PP);
        assert(gpio->Pull == GPIO_NOPULL);
        assert(gpio->Speed == GPIO_SPEED_FREQ_LOW);
        led_gpio_configured = true;
    } else if (gpio->Pin == GPIO_PIN_11) {
        assert(gpio->Mode == GPIO_MODE_INPUT);
        assert(gpio->Pull == GPIO_NOPULL);
        assert(gpio->Speed == GPIO_SPEED_FREQ_LOW);
        button_gpio_configured = true;
    } else {
        assert(!"unexpected GPIOI pin");
    }
}

GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    assert(port == GPIOI && pin == GPIO_PIN_11);
    return (port->IDR & pin) != 0U ? GPIO_PIN_SET : GPIO_PIN_RESET;
}

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pin, GPIO_PinState state)
{
    (void)state;
    assert(port == GPIOI && pin == GPIO_PIN_1);
}

void HAL_GPIO_TogglePin(GPIO_TypeDef *port, uint16_t pin)
{
    assert(port == GPIOI && pin == GPIO_PIN_1);
}

static void reset_state(void)
{
    memset(&test_core, 0, sizeof test_core);
    memset(&test_mpu, 0, sizeof test_mpu);
    memset(&test_fpu, 0, sizeof test_fpu);
    memset(&test_core_debug, 0, sizeof test_core_debug);
    memset(&test_dwt, 0, sizeof test_dwt);
    memset(&test_board_rcc, 0, sizeof test_board_rcc);
    memset(&test_board_pwr, 0, sizeof test_board_pwr);
    memset(&test_board_gpio, 0, sizeof test_board_gpio);
    memset(regions, 0, sizeof regions);
    memset(region_configured, 0, sizeof region_configured);
    test_primask = 0U;
    test_ipsr = 0U;
    test_basepri = 0U;
    test_faultmask = 0U;
    dcache_enables = 0U;
    dcache_disables = 0U;
    dcache_clean_invalidates = 0U;
    icache_enables = 0U;
    mpu_disabled_while_dcache_active = false;
    led_gpio_configured = false;
    button_gpio_configured = false;
    rcc_deinit_calls = 0U;
    board_test_configure_msp(NULL, 0U, 0U);
}

static void check_msp_stack_watermarks(void)
{
    uint32_t msp_words[1024];
    uint32_t used = 0U;
    uint32_t total = 0U;
    size_t i;

    reset_state();
    assert(!board_msp_stack_usage(&used, &total));
    assert(!board_msp_stack_usage(NULL, &total));
    assert(!board_msp_stack_usage(&used, NULL));

    for (i = 0U; i < 1024U; ++i) {
        msp_words[i] = 0x55AA55AAUL;
    }
    /* Active frame leaving less than 64-byte cushion must be rejected cleanly. */
    board_test_configure_msp(msp_words, 1024U, 4096U - 32U);
    assert(!board_msp_stack_usage(&used, &total));

    /* 4096-byte CSTACK with active_top_bytes = 0 preserves top 64-byte live cushion. */
    for (i = 0U; i < 1024U; ++i) {
        msp_words[i] = 0x55AA55AAUL;
    }
    board_test_configure_msp(msp_words, 1024U, 0U);
    for (i = 0U; i < 1008U; ++i) {
        assert(msp_words[i] == 0xA5A5A5A5UL);
    }
    for (i = 1008U; i < 1024U; ++i) {
        assert(msp_words[i] == 0x55AA55AAUL);
    }
    assert(!board_msp_stack_usage(NULL, &total));
    assert(!board_msp_stack_usage(&used, NULL));
    assert(board_msp_stack_usage(&used, &total));
    assert(total == 4096U && used == 64U);

    /* Non-zero active top frame (128 B) + 64 B live cushion = 192 B preserved. */
    for (i = 0U; i < 1024U; ++i) {
        msp_words[i] = 0x55AA55AAUL;
    }
    board_test_configure_msp(msp_words, 1024U, 128U);
    for (i = 976U; i < 1024U; ++i) {
        assert(msp_words[i] == 0x55AA55AAUL);
    }
    assert(board_msp_stack_usage(&used, &total));
    assert(total == 4096U && used == 192U);

    /* Simulated deeper exception/ISR frame overwriting down to word 832 (768 B used). */
    msp_words[832] = 0xDEADBEEFUL;
    assert(board_msp_stack_usage(&used, &total));
    assert(total == 4096U && used == 768U);

    /* Zero untouched words remaining -> exact 4096 B used. */
    msp_words[0] = 0xCAFEBABEUL;
    assert(board_msp_stack_usage(&used, &total));
    assert(total == 4096U && used == 4096U);
}

int main(void)
{
    assert(BOARD_DMA_REGION_BASE == 0x2004C000UL);
    assert(BOARD_DMA_REGION_SIZE == 0x00004000UL);

    reset_state();
    assert(!board_dma_buffer_coherent(NULL, 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C000U), 0U));
    assert(board_dma_buffer_coherent(dma_ptr(0x20001000U), 64U));

    /* Before board_init() configures Region 3, D-Cache active must reject even if MPU->CTRL is set. */
    test_core.CCR = SCB_CCR_DC_Msk;
    test_mpu.CTRL = MPU_PRIVILEGED_DEFAULT | MPU_CTRL_ENABLE_Msk;
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C000U), 32U));

    /* Cold boot: FPU disabled, MPU Regions 0..3 enabled BEFORE SCB_EnableDCache(). */
    reset_state();
    test_core.CPACR = 0xFUL << 20;
    test_fpu.FPCCR = FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk;
    assert(board_init());
    assert(led_gpio_configured && button_gpio_configured);
    test_board_gpio.IDR = 0U;
    assert(!board_user_button_pressed());
    test_board_gpio.IDR = (uint32_t)~(uint32_t)GPIO_PIN_11;
    assert(!board_user_button_pressed());
    test_board_gpio.IDR = GPIO_PIN_11;
    assert(board_user_button_pressed());
    test_board_gpio.IDR = 0U;
    assert(!board_user_button_pressed());
    assert_early_mpu_ready();
    assert(dcache_enables == 1U && dcache_clean_invalidates == 0U && dcache_disables == 0U);
    assert(icache_enables == 1U);
    assert((test_core.CCR & SCB_CCR_DC_Msk) != 0U);
    assert((test_core.CCR & SCB_CCR_IC_Msk) != 0U);
    assert(!mpu_disabled_while_dcache_active);

    /* board_dma_buffer_coherent() bounds, alignment, overflow, and MPU->CTRL checks with CCR.DC = 1. */
    assert(board_dma_buffer_coherent(dma_ptr(0x2004C000U), 16384U));
    assert(board_dma_buffer_coherent(dma_ptr(0x2004C000U), 32U));
    assert(board_dma_buffer_coherent(dma_ptr(0x2004FFE0U), 32U));
    assert(!board_dma_buffer_coherent(NULL, 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C000U), 0U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004BFE0U), 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C004U), 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004FFE0U), 64U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x20050000U), 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x20050020U), 32U));
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C000U), SIZE_MAX));

    test_mpu.CTRL = 0U;
    assert(!board_dma_buffer_coherent(dma_ptr(0x2004C000U), 32U));

    /* Warm boot with CCR.DC already set: must clean+invalidate D-Cache after MPU setup without disabling MPU. */
    reset_state();
    test_core.CCR = SCB_CCR_DC_Msk;
    test_mpu.CTRL = MPU_PRIVILEGED_DEFAULT | MPU_CTRL_ENABLE_Msk;
    test_core.CPACR = 0xFUL << 20;
    test_fpu.FPCCR = FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk;
    assert(board_init());
    assert_early_mpu_ready();
    assert(dcache_enables == 0U && dcache_clean_invalidates == 1U && dcache_disables == 0U);
    assert((test_core.CCR & SCB_CCR_DC_Msk) != 0U);
    assert(!mpu_disabled_while_dcache_active);
    assert(board_dma_buffer_coherent(dma_ptr(0x2004C000U), 16384U));

    /* Bootloader handoff with SYSCLK already on PLL: must return to HSI before reconfiguring PLL. */
    reset_state();
    test_board_rcc.CFGR = RCC_CFGR_SWS_PLL;
    assert(board_init());
    assert(rcc_deinit_calls == 1U);
    assert((test_board_rcc.CFGR & RCC_CFGR_SWS) == RCC_CFGR_SWS_HSI);

    check_msp_stack_watermarks();

    puts("PASS: board_init configures early MPU before D-Cache and enforces .dma coherency");
    return 0;
}
