#include "board.h"
#include "stm32f7xx_hal.h"

#define BOARD_STACK_PATTERN 0xA5A5A5A5UL
#define BOARD_MSP_CUSHION_BYTES 64U

#ifdef __ICCARM__
#pragma section = "CSTACK"
#endif

static volatile uint32_t startup_error;
static bool dma_mpu_ready;
static uint32_t *msp_stack_base;
static uint32_t msp_stack_words;

#if defined(__ICCARM__) || defined(TEST_BOARD)
static void paint_msp_window(uint32_t *base, uint32_t *limit, uintptr_t sp)
{
    uintptr_t base_addr = (uintptr_t)base;
    uintptr_t limit_addr = (uintptr_t)limit;
    uintptr_t paint_end;
    size_t total_words;
    size_t paint_words;
    size_t i;

    if (base == NULL || limit == NULL || (base_addr & 3U) != 0U ||
        (limit_addr & 3U) != 0U || limit_addr <= base_addr ||
        sp < base_addr + BOARD_MSP_CUSHION_BYTES || sp > limit_addr) {
        msp_stack_base = NULL;
        msp_stack_words = 0U;
        return;
    }
    total_words = (size_t)((limit_addr - base_addr) / sizeof(uint32_t));
    if (total_words == 0U || total_words > (size_t)(UINT32_MAX / sizeof(uint32_t))) {
        msp_stack_base = NULL;
        msp_stack_words = 0U;
        return;
    }
    paint_end = (sp & ~(uintptr_t)3U) - BOARD_MSP_CUSHION_BYTES;
    paint_words = (size_t)((paint_end - base_addr) / sizeof(uint32_t));
    for (i = 0U; i < paint_words; ++i) {
        base[i] = BOARD_STACK_PATTERN;
    }
    msp_stack_base = base;
    msp_stack_words = (uint32_t)total_words;
}
#endif

#ifdef TEST_BOARD
void board_test_configure_msp(uint32_t *words, size_t word_count, size_t active_top_bytes)
{
    size_t total_bytes;

    if (words == NULL || word_count == 0U ||
        word_count > (size_t)(UINT32_MAX / sizeof(uint32_t))) {
        msp_stack_base = NULL;
        msp_stack_words = 0U;
        return;
    }
    total_bytes = word_count * sizeof(uint32_t);
    if (active_top_bytes > total_bytes) {
        msp_stack_base = NULL;
        msp_stack_words = 0U;
        return;
    }
    paint_msp_window(words, words + word_count,
                     (uintptr_t)(words + word_count) - active_top_bytes);
}
#endif

bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes)
{
    const volatile uint32_t *base = msp_stack_base;
    uint32_t words = msp_stack_words;
    uint32_t free_words = 0U;
    uint32_t total;

    if (used_bytes == NULL || total_bytes == NULL || base == NULL || words == 0U) {
        return false;
    }
    while (free_words < words && base[free_words] == BOARD_STACK_PATTERN) {
        ++free_words;
    }
    total = words * (uint32_t)sizeof(uint32_t);
    *used_bytes = total - (free_words * (uint32_t)sizeof(uint32_t));
    *total_bytes = total;
    return true;
}

static void configure_early_mpu(void)
{
    MPU_Region_InitTypeDef region = {0};
    uint8_t number;

    dma_mpu_ready = false;
    if ((SCB->CCR & SCB_CCR_DC_Msk) == 0U || (MPU->CTRL & MPU_CTRL_ENABLE_Msk) == 0U) {
        HAL_MPU_Disable();
    }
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
    region.BaseAddress = BOARD_DMA_REGION_BASE;
    region.Size = MPU_REGION_SIZE_16KB;
    region.AccessPermission = MPU_REGION_FULL_ACCESS;
    region.TypeExtField = MPU_TEX_LEVEL1;
    HAL_MPU_ConfigRegion(&region);

    region.Enable = MPU_REGION_DISABLE;
    region.BaseAddress = 0U;
    for (number = MPU_REGION_NUMBER4; number <= MPU_REGION_NUMBER7; ++number) {
        region.Number = number;
        HAL_MPU_ConfigRegion(&region);
    }

    __DSB();
    __ISB();
    HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);
    dma_mpu_ready = true;
}

bool board_dma_buffer_coherent(const void *buffer, size_t size)
{
    uintptr_t address;
    uintptr_t base = (uintptr_t)BOARD_DMA_REGION_BASE;
    uintptr_t end = (uintptr_t)(BOARD_DMA_REGION_BASE + BOARD_DMA_REGION_SIZE);

    if (buffer == NULL || size == 0U) {
        return false;
    }
    if ((SCB->CCR & SCB_CCR_DC_Msk) == 0U) {
        return true;
    }
    if (!dma_mpu_ready || (MPU->CTRL & MPU_CTRL_ENABLE_Msk) == 0U) {
        return false;
    }
#ifndef TEST_BOARD
    {
        uint32_t mask = __get_PRIMASK();
        uint32_t rbar;
        uint32_t rasr;
        uint32_t expected_rasr =
            ((uint32_t)MPU_REGION_FULL_ACCESS << MPU_RASR_AP_Pos) |
            ((uint32_t)MPU_TEX_LEVEL1 << MPU_RASR_TEX_Pos) |
            ((uint32_t)MPU_ACCESS_SHAREABLE << MPU_RASR_S_Pos) |
            ((uint32_t)MPU_REGION_SIZE_16KB << MPU_RASR_SIZE_Pos) |
            MPU_RASR_ENABLE_Msk;
        uint32_t checked_mask =
            MPU_RASR_AP_Msk | MPU_RASR_TEX_Msk | MPU_RASR_C_Msk |
            MPU_RASR_B_Msk | MPU_RASR_S_Msk | MPU_RASR_SRD_Msk |
            MPU_RASR_SIZE_Msk | MPU_RASR_ENABLE_Msk;

        __disable_irq();
        MPU->RNR = MPU_REGION_NUMBER3;
        __DSB();
        rbar = MPU->RBAR;
        rasr = MPU->RASR;
        __set_PRIMASK(mask);
        if ((rbar & MPU_RBAR_ADDR_Msk) != BOARD_DMA_REGION_BASE ||
            (rasr & checked_mask) != expected_rasr) {
            return false;
        }
    }
#endif
    address = (uintptr_t)buffer;
    if ((address & 31U) != 0U || address < base || address > end) {
        return false;
    }
    return size <= (size_t)(end - address);
}

bool board_init(void)
{
    RCC_OscInitTypeDef oscillator = {0};
    RCC_ClkInitTypeDef clocks = {0};
    GPIO_InitTypeDef led = {0};
    GPIO_InitTypeDef button = {0};

#ifdef __ICCARM__
    paint_msp_window((uint32_t *)__section_begin("CSTACK"),
                     (uint32_t *)__section_end("CSTACK"),
                     (uintptr_t)__get_MSP());
#endif
    FPU->FPCCR &= ~(FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk);
    SCB->CPACR &= ~(0xFUL << 20);
    __DSB();
    __ISB();
    configure_early_mpu();
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U) {
        SCB_CleanInvalidateDCache();
    } else {
        SCB_EnableDCache();
    }
    SCB_EnableICache();
    if (HAL_Init() != HAL_OK) {
        startup_error = 0x100U;
        return false;
    }
    if ((RCC->CFGR & RCC_CFGR_SWS) != RCC_CFGR_SWS_HSI) {
        if (HAL_RCC_DeInit() != HAL_OK) {
            startup_error = 0x106U;
            return false;
        }
    }
    __HAL_RCC_PWR_CLK_ENABLE();
    __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
    oscillator.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    oscillator.HSEState = RCC_HSE_ON;
    oscillator.PLL.PLLState = RCC_PLL_ON;
    oscillator.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    oscillator.PLL.PLLM = 25;
    oscillator.PLL.PLLN = 432;
    oscillator.PLL.PLLP = RCC_PLLP_DIV2;
    oscillator.PLL.PLLQ = 9;
    if (HAL_RCC_OscConfig(&oscillator) != HAL_OK) {
        startup_error = 0x101U;
        return false;
    }
    if (HAL_PWREx_EnableOverDrive() != HAL_OK) {
        startup_error = 0x102U;
        return false;
    }
    clocks.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                       RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clocks.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clocks.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clocks.APB1CLKDivider = RCC_HCLK_DIV4;
    clocks.APB2CLKDivider = RCC_HCLK_DIV2;
    if (HAL_RCC_ClockConfig(&clocks, FLASH_LATENCY_7) != HAL_OK) {
        startup_error = 0x103U;
        return false;
    }
    __HAL_RCC_GPIOI_CLK_ENABLE();
    led.Pin = GPIO_PIN_1;
    led.Mode = GPIO_MODE_OUTPUT_PP;
    led.Pull = GPIO_NOPULL;
    led.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOI, &led);
    HAL_GPIO_WritePin(GPIOI, GPIO_PIN_1, GPIO_PIN_RESET);
    button.Pin = GPIO_PIN_11;
    button.Mode = GPIO_MODE_INPUT;
    button.Pull = GPIO_NOPULL;
    button.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOI, &button);

    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    /* Cortex-M7 protects DWT writes until its lock-access key is supplied. */
    DWT->LAR = 0xC5ACCE55UL;
    if ((DWT->CTRL & DWT_CTRL_NOCYCCNT_Msk) != 0U) {
        startup_error = 0x104U;
        return false;
    }
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    __NOP();
    __NOP();
    __NOP();
    if (DWT->CYCCNT == 0) {
        startup_error = 0x105U;
        return false;
    }
    return true;
}

void board_led_toggle(void)
{
    HAL_GPIO_TogglePin(GPIOI, GPIO_PIN_1);
}

void board_led_set(bool on)
{
    HAL_GPIO_WritePin(GPIOI, GPIO_PIN_1, on ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

bool board_user_button_pressed(void)
{
    return HAL_GPIO_ReadPin(GPIOI, GPIO_PIN_11) == GPIO_PIN_SET;
}

void board_fail_stop(uint32_t error_code)
{
    GPIO_InitTypeDef led = {0};
    if (startup_error == 0) {
        startup_error = error_code;
    }
    __HAL_RCC_GPIOI_CLK_ENABLE();
    led.Pin = GPIO_PIN_1;
    led.Mode = GPIO_MODE_OUTPUT_PP;
    led.Pull = GPIO_NOPULL;
    led.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(GPIOI, &led);
    HAL_GPIO_WritePin(GPIOI, GPIO_PIN_1, GPIO_PIN_SET);
    __disable_irq();
    for (;;) {
        __WFI();
    }
}
