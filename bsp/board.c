#include "board.h"
#include "stm32f7xx_hal.h"

static volatile uint32_t startup_error;

bool board_init(void)
{
    RCC_OscInitTypeDef oscillator = {0};
    RCC_ClkInitTypeDef clocks = {0};
    GPIO_InitTypeDef led = {0};

    FPU->FPCCR &= ~(FPU_FPCCR_ASPEN_Msk | FPU_FPCCR_LSPEN_Msk);
    SCB->CPACR &= ~(0xFUL << 20);
    __DSB();
    __ISB();
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U) {
        SCB_DisableDCache();
    }
    SCB_EnableICache();
    if (HAL_Init() != HAL_OK) {
        startup_error = 0x100U;
        return false;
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
