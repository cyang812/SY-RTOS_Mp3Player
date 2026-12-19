#include "main.h"
#include "sfu_low_level.h"

void HAL_MspInit(void)
{
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_NVIC_SetPriorityGrouping(NVIC_PRIORITYGROUP_4);
  HAL_NVIC_SetPriority(MemoryManagement_IRQn, 0U, 0U);
  HAL_NVIC_SetPriority(BusFault_IRQn, 0U, 0U);
  HAL_NVIC_SetPriority(UsageFault_IRQn, 0U, 0U);
  HAL_NVIC_SetPriority(DebugMonitor_IRQn, 0U, 0U);
  HAL_NVIC_SetPriority(SysTick_IRQn, 0U, 0U);
}

void HAL_UART_MspInit(UART_HandleTypeDef *huart)
{
  SFU_LL_UART_MspInit(huart);
}

void HAL_UART_MspDeInit(UART_HandleTypeDef *huart)
{
  SFU_LL_UART_MspDeInit(huart);
}
