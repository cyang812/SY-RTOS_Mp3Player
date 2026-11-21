#ifndef TEST_STM32F7XX_HAL_H
#define TEST_STM32F7XX_HAL_H

#pragma push_macro("ERROR")
#pragma push_macro("LPTR")
#undef ERROR
#undef LPTR
#include "..\..\third_party\stm32cubef7\Drivers\STM32F7xx_HAL_Driver\Inc\stm32f7xx_hal.h"
#include "stm32f7xx_hal_uart.h"
#pragma pop_macro("LPTR")
#pragma pop_macro("ERROR")

extern SDMMC_TypeDef test_sdmmc;
extern DMA_Stream_TypeDef test_dma[2];
extern GPIO_TypeDef test_gpio[2];
extern USART_TypeDef test_usart;
extern GPIO_TypeDef test_uart_gpio[2];

#undef SDMMC1
#undef DMA2_Stream3
#undef DMA2_Stream6
#undef GPIOC
#undef GPIOD
#define SDMMC1 (&test_sdmmc)
#define DMA2_Stream3 (&test_dma[0])
#define DMA2_Stream6 (&test_dma[1])
#define GPIOC (&test_gpio[0])
#define GPIOD (&test_gpio[1])
#undef GPIOA
#undef GPIOB
#undef USART1
#define GPIOA (&test_uart_gpio[0])
#define GPIOB (&test_uart_gpio[1])
#define USART1 (&test_usart)

#undef __HAL_RCC_GPIOC_CLK_ENABLE
#undef __HAL_RCC_GPIOD_CLK_ENABLE
#undef __HAL_RCC_SDMMC1_CLK_ENABLE
#undef __HAL_RCC_DMA2_CLK_ENABLE
#define __HAL_RCC_GPIOC_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOD_CLK_ENABLE() ((void)0)
#define __HAL_RCC_SDMMC1_CLK_ENABLE() ((void)0)
#define __HAL_RCC_DMA2_CLK_ENABLE() ((void)0)
#undef __HAL_RCC_GPIOA_CLK_ENABLE
#undef __HAL_RCC_GPIOB_CLK_ENABLE
#undef __HAL_RCC_USART1_CLK_ENABLE
#define __HAL_RCC_GPIOA_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOB_CLK_ENABLE() ((void)0)
#define __HAL_RCC_USART1_CLK_ENABLE() ((void)0)

#endif
