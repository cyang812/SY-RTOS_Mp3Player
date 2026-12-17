#ifndef APP_HW_H
#define APP_HW_H

#include "stm32f7xx_hal.h"

/* STM32F746G-Discovery LD1 (Green LED on PI1) and B1 (Blue User Button on PI11, active HIGH) */
#define LED_GREEN            0U
#define SFU_LED_GPIO_PORT    GPIOI
#define SFU_LED_PIN          GPIO_PIN_1
#define SFU_BTN_GPIO_PORT    GPIOI
#define SFU_BTN_PIN          GPIO_PIN_11

static inline void BSP_LED_Init(uint32_t led)
{
  GPIO_InitTypeDef gpio = {0};
  (void)led;
  __HAL_RCC_GPIOI_CLK_ENABLE();
  gpio.Pin = SFU_LED_PIN;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(SFU_LED_GPIO_PORT, &gpio);
  HAL_GPIO_WritePin(SFU_LED_GPIO_PORT, SFU_LED_PIN, GPIO_PIN_RESET);
}

static inline void BSP_LED_On(uint32_t led)
{
  (void)led;
  HAL_GPIO_WritePin(SFU_LED_GPIO_PORT, SFU_LED_PIN, GPIO_PIN_SET);
}

static inline void BSP_LED_Off(uint32_t led)
{
  (void)led;
  HAL_GPIO_WritePin(SFU_LED_GPIO_PORT, SFU_LED_PIN, GPIO_PIN_RESET);
}

static inline void BSP_LED_Toggle(uint32_t led)
{
  (void)led;
  HAL_GPIO_TogglePin(SFU_LED_GPIO_PORT, SFU_LED_PIN);
}

static inline void BUTTON_INIT(void)
{
  GPIO_InitTypeDef gpio = {0};
  __HAL_RCC_GPIOI_CLK_ENABLE();
  gpio.Pin = SFU_BTN_PIN;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(SFU_BTN_GPIO_PORT, &gpio);
}

#define BUTTON_PUSHED() ((uint32_t)HAL_GPIO_ReadPin(SFU_BTN_GPIO_PORT, SFU_BTN_PIN) == (uint32_t)GPIO_PIN_SET)

#endif /* APP_HW_H */
