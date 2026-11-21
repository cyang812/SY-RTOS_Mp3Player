#include "stm32f7xx_hal.h"

void TIM6_DAC_IRQHandler(void);

static TIM_HandleTypeDef tick_timer;

HAL_StatusTypeDef HAL_InitTick(uint32_t priority)
{
    RCC_ClkInitTypeDef clocks;
    uint32_t latency;
    uint32_t frequency;
    HAL_StatusTypeDef result;

    if (priority >= (1UL << __NVIC_PRIO_BITS)) {
        return HAL_ERROR;
    }
    __HAL_RCC_TIM6_CLK_ENABLE();
    HAL_RCC_GetClockConfig(&clocks, &latency);
    frequency = HAL_RCC_GetPCLK1Freq();
    if (clocks.APB1CLKDivider != RCC_HCLK_DIV1) {
        frequency *= 2U;
    }
    if (frequency < 1000000U || frequency % 1000000U != 0U) {
        return HAL_ERROR;
    }
    tick_timer.Instance = TIM6;
    tick_timer.Init.Prescaler = frequency / 1000000U - 1U;
    tick_timer.Init.CounterMode = TIM_COUNTERMODE_UP;
    tick_timer.Init.Period = 999U;
    tick_timer.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
    tick_timer.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
    result = HAL_TIM_Base_Init(&tick_timer);
    if (result != HAL_OK) {
        return result;
    }
    HAL_NVIC_SetPriority(TIM6_DAC_IRQn, priority, 0);
    HAL_NVIC_EnableIRQ(TIM6_DAC_IRQn);
    uwTickPrio = priority;
    return HAL_TIM_Base_Start_IT(&tick_timer);
}

void HAL_SuspendTick(void)
{
    __HAL_TIM_DISABLE_IT(&tick_timer, TIM_IT_UPDATE);
}

void HAL_ResumeTick(void)
{
    __HAL_TIM_ENABLE_IT(&tick_timer, TIM_IT_UPDATE);
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *timer)
{
    if (timer->Instance == TIM6) {
        HAL_IncTick();
    }
}

void TIM6_DAC_IRQHandler(void)
{
    HAL_TIM_IRQHandler(&tick_timer);
}
