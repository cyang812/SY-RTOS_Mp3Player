#ifndef STM32F7XX_HAL_CONF_H
#define STM32F7XX_HAL_CONF_H

#define HAL_MODULE_ENABLED
#define HAL_RCC_MODULE_ENABLED
#define HAL_GPIO_MODULE_ENABLED
#define HAL_DMA_MODULE_ENABLED
#define HAL_CORTEX_MODULE_ENABLED
#define HAL_FLASH_MODULE_ENABLED
#define HAL_PWR_MODULE_ENABLED
#define HAL_TIM_MODULE_ENABLED
#define HAL_SAI_MODULE_ENABLED
#define HAL_I2C_MODULE_ENABLED
#define HAL_SD_MODULE_ENABLED
#define HAL_UART_MODULE_ENABLED
#define HAL_LTDC_MODULE_ENABLED
#define HAL_DMA2D_MODULE_ENABLED
#define HAL_SDRAM_MODULE_ENABLED
#define HAL_QSPI_MODULE_ENABLED
#define HAL_PCD_MODULE_ENABLED
#define HAL_ETH_MODULE_ENABLED
#define HAL_RTC_MODULE_ENABLED

#define HSE_VALUE                 25000000U
#define HSE_STARTUP_TIMEOUT       100U
#define HSI_VALUE                 16000000U
#define LSI_VALUE                 32000U
#define LSE_VALUE                 32768U
#define LSE_STARTUP_TIMEOUT       5000U
#define PHY_READ_TO               200U
#define PHY_WRITE_TO              200U
#define EXTERNAL_CLOCK_VALUE      12288000U
#define VDD_VALUE                 3300U
#define TICK_INT_PRIORITY         13U
#define USE_RTOS                  0U
#define PREFETCH_ENABLE           1U
#define ART_ACCELERATOR_ENABLE    1U
#define USE_SD_TRANSCEIVER        0U
#define USE_HAL_I2C_REGISTER_CALLBACKS 0U
#define USE_HAL_LTDC_REGISTER_CALLBACKS 0U
#define USE_HAL_DMA2D_REGISTER_CALLBACKS 0U
#define USE_HAL_PCD_REGISTER_CALLBACKS 0U
#define USE_HAL_ETH_REGISTER_CALLBACKS 0U
#define USE_HAL_SAI_REGISTER_CALLBACKS 0U
#define USE_HAL_SD_REGISTER_CALLBACKS  0U
#define USE_HAL_TIM_REGISTER_CALLBACKS 0U
#define USE_HAL_UART_REGISTER_CALLBACKS 0U
#define USE_HAL_RTC_REGISTER_CALLBACKS 0U

#include "stm32f7xx_hal_rcc.h"
#include "stm32f7xx_hal_gpio.h"
#include "stm32f7xx_hal_dma.h"
#include "stm32f7xx_hal_cortex.h"
#include "stm32f7xx_hal_flash.h"
#include "stm32f7xx_hal_pwr.h"
#include "stm32f7xx_hal_tim.h"
#include "stm32f7xx_hal_sai.h"
#include "stm32f7xx_hal_i2c.h"
#include "stm32f7xx_hal_sd.h"
#include "stm32f7xx_hal_uart.h"
#include "stm32f7xx_hal_ltdc.h"
#include "stm32f7xx_hal_dma2d.h"
#include "stm32f7xx_hal_sdram.h"
#include "stm32f7xx_hal_qspi.h"
#include "stm32f7xx_hal_pcd.h"
#include "stm32f7xx_hal_eth.h"
#include "stm32f7xx_hal_rtc.h"

#define assert_param(expression) ((void)0U)

#endif
