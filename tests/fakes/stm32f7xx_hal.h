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
#undef __HAL_RCC_GPIOH_CLK_ENABLE
#undef __HAL_RCC_I2C3_CLK_ENABLE
#define __HAL_RCC_GPIOH_CLK_ENABLE() ((void)0)
#define __HAL_RCC_I2C3_CLK_ENABLE() ((void)0)

#ifdef TEST_CONTROL_BUS
extern I2C_TypeDef test_control_i2c;
void test_control_bus_reset(void);
#undef I2C3
#define I2C3 (&test_control_i2c)
#undef __HAL_RCC_I2C3_FORCE_RESET
#undef __HAL_RCC_I2C3_RELEASE_RESET
#define __HAL_RCC_I2C3_FORCE_RESET() test_control_bus_reset()
#define __HAL_RCC_I2C3_RELEASE_RESET() ((void)0)
#endif

#ifdef TEST_DISPLAY
extern FMC_Bank1_TypeDef test_fmc_bank1;
extern LTDC_TypeDef test_ltdc;
extern LTDC_Layer_TypeDef test_ltdc_layer[2];
extern DMA2D_TypeDef test_dma2d;
extern QUADSPI_TypeDef test_quadspi;
extern uint32_t test_bkpsram[1024];
void test_display_pwr_clk_enable(void);
void test_display_bkpsram_clk_enable(void);
void test_display_dma2d_clk_enable(void);
void test_display_dma2d_clear_flag(DMA2D_HandleTypeDef *handle, uint32_t flag);
void test_display_ltdc_clear_flag(LTDC_HandleTypeDef *handle, uint32_t flag);
void test_display_ltdc_reload_immediate(LTDC_HandleTypeDef *handle);
#undef FMC_Bank1
#define FMC_Bank1 (&test_fmc_bank1)
#undef LTDC
#define LTDC (&test_ltdc)
#undef LTDC_LAYER
#define LTDC_LAYER(__HANDLE__, __LAYER__) (&test_ltdc_layer[(__LAYER__)])
#undef DMA2D
#define DMA2D (&test_dma2d)
#undef __HAL_RCC_DMA2D_CLK_ENABLE
#define __HAL_RCC_DMA2D_CLK_ENABLE() test_display_dma2d_clk_enable()
#undef __HAL_DMA2D_CLEAR_FLAG
#define __HAL_DMA2D_CLEAR_FLAG(__HANDLE__, __FLAG__) test_display_dma2d_clear_flag((__HANDLE__), (__FLAG__))
#undef __HAL_LTDC_CLEAR_FLAG
#define __HAL_LTDC_CLEAR_FLAG(__HANDLE__, __FLAG__) test_display_ltdc_clear_flag((__HANDLE__), (__FLAG__))
#undef __HAL_LTDC_RELOAD_IMMEDIATE_CONFIG
#define __HAL_LTDC_RELOAD_IMMEDIATE_CONFIG(__HANDLE__) test_display_ltdc_reload_immediate((__HANDLE__))
#undef QUADSPI
#define QUADSPI (&test_quadspi)
#undef BKPSRAM_BASE
#define BKPSRAM_BASE ((uintptr_t)test_bkpsram)
#undef __HAL_RCC_PWR_CLK_ENABLE
#undef __HAL_RCC_BKPSRAM_CLK_ENABLE
#define __HAL_RCC_PWR_CLK_ENABLE() test_display_pwr_clk_enable()
#define __HAL_RCC_BKPSRAM_CLK_ENABLE() test_display_bkpsram_clk_enable()
#undef __HAL_RCC_LTDC_CLK_ENABLE
#undef __HAL_RCC_GPIOE_CLK_ENABLE
#undef __HAL_RCC_GPIOG_CLK_ENABLE
#undef __HAL_RCC_GPIOI_CLK_ENABLE
#undef __HAL_RCC_GPIOJ_CLK_ENABLE
#undef __HAL_RCC_GPIOK_CLK_ENABLE
#define __HAL_RCC_LTDC_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOE_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOG_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOI_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOJ_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOK_CLK_ENABLE() ((void)0)
#endif

#ifdef TEST_AUDIO_OUTPUT
extern SAI_Block_TypeDef test_audio_sai;
extern DMA_Stream_TypeDef test_audio_dma;
extern GPIO_TypeDef test_audio_gpio;
#undef SAI2_Block_A
#undef DMA2_Stream4
#undef GPIOI
#define SAI2_Block_A (&test_audio_sai)
#define DMA2_Stream4 (&test_audio_dma)
#define GPIOI (&test_audio_gpio)
#undef __HAL_RCC_GPIOI_CLK_ENABLE
#undef __HAL_RCC_SAI2_CLK_ENABLE
#define __HAL_RCC_GPIOI_CLK_ENABLE() ((void)0)
#define __HAL_RCC_SAI2_CLK_ENABLE() ((void)0)
#undef __HAL_DMA_GET_FLAG
#undef __HAL_DMA_GET_HT_FLAG_INDEX
#undef __HAL_DMA_GET_TC_FLAG_INDEX
#define __HAL_DMA_GET_FLAG(handle, flag) 0U
#define __HAL_DMA_GET_HT_FLAG_INDEX(handle) 1U
#define __HAL_DMA_GET_TC_FLAG_INDEX(handle) 2U
#endif

#ifdef TEST_BOARD
extern RCC_TypeDef test_board_rcc;
extern PWR_TypeDef test_board_pwr;
extern GPIO_TypeDef test_board_gpio;
#undef RCC
#undef PWR
#undef GPIOI
#define RCC (&test_board_rcc)
#define PWR (&test_board_pwr)
#define GPIOI (&test_board_gpio)
#endif

#ifdef TEST_USB_MSC_DEVICE
struct __USB_OTG_GlobalTypeDef_Stub;
extern USB_OTG_GlobalTypeDef test_usb_otg_fs;
void test_usb_gpioa_clk_enable(void);
void test_usb_otg_fs_clk_enable(void);
void test_usb_otg_fs_clk_disable(void);
#undef USB_OTG_FS
#define USB_OTG_FS (&test_usb_otg_fs)
#undef __HAL_RCC_GPIOA_CLK_ENABLE
#define __HAL_RCC_GPIOA_CLK_ENABLE() test_usb_gpioa_clk_enable()
#undef __HAL_RCC_USB_OTG_FS_CLK_ENABLE
#define __HAL_RCC_USB_OTG_FS_CLK_ENABLE() test_usb_otg_fs_clk_enable()
#undef __HAL_RCC_USB_OTG_FS_CLK_DISABLE
#define __HAL_RCC_USB_OTG_FS_CLK_DISABLE() test_usb_otg_fs_clk_disable()
#endif

#ifdef TEST_SBSFU_QSPI
extern QUADSPI_TypeDef test_quadspi;
extern GPIO_TypeDef test_gpio_e;
#undef QUADSPI
#define QUADSPI (&test_quadspi)
#undef GPIOE
#define GPIOE (&test_gpio_e)
#undef __HAL_RCC_QSPI_CLK_ENABLE
#undef __HAL_RCC_QSPI_CLK_DISABLE
#undef __HAL_RCC_QSPI_FORCE_RESET
#undef __HAL_RCC_QSPI_RELEASE_RESET
#undef __HAL_RCC_GPIOE_CLK_ENABLE
#define __HAL_RCC_QSPI_CLK_ENABLE() ((void)0)
#define __HAL_RCC_QSPI_CLK_DISABLE() ((void)0)
#define __HAL_RCC_QSPI_FORCE_RESET() ((void)0)
#define __HAL_RCC_QSPI_RELEASE_RESET() ((void)0)
#define __HAL_RCC_GPIOE_CLK_ENABLE() ((void)0)
#endif

#ifdef TEST_SBSFU_HANDOFF
#include "stm32f7xx_hal_crc.h"
#include "mapping_export.h"
extern GPIO_TypeDef test_board_gpio;
void test_handoff_set_latency(uint32_t lat);
#undef GPIOI
#define GPIOI (&test_board_gpio)
#undef __HAL_RCC_GPIOI_CLK_ENABLE
#undef __HAL_RCC_CRC_CLK_ENABLE
#undef __HAL_RCC_CRC_CLK_DISABLE
#undef __HAL_RCC_USART1_CLK_DISABLE
#undef __HAL_RCC_USART1_FORCE_RESET
#undef __HAL_RCC_USART1_RELEASE_RESET
#undef __HAL_FLASH_SET_LATENCY
#define __HAL_RCC_GPIOI_CLK_ENABLE() ((void)0)
#define __HAL_RCC_CRC_CLK_ENABLE() ((void)0)
#define __HAL_RCC_CRC_CLK_DISABLE() ((void)0)
#define __HAL_RCC_USART1_CLK_DISABLE() ((void)0)
#define __HAL_RCC_USART1_FORCE_RESET() ((void)0)
#define __HAL_RCC_USART1_RELEASE_RESET() ((void)0)
#define __HAL_FLASH_SET_LATENCY(lat) test_handoff_set_latency((lat))
#ifdef TEST_SBSFU_FLASH_INT
extern FLASH_TypeDef test_flash_regs;
#undef FLASH
#define FLASH (&test_flash_regs)
#endif
#endif

#ifdef TEST_ETH_NET
extern GPIO_TypeDef test_eth_gpiog;
extern ETH_TypeDef test_eth;
extern uint8_t test_eth_uid[12];
void test_eth_gpioa_clk_enable(void);
void test_eth_gpioc_clk_enable(void);
void test_eth_gpiog_clk_enable(void);
void test_eth_clk_enable(void);
void test_eth_clk_disable(void);
void test_eth_syscfg_clk_enable(void);
#undef GPIOG
#undef ETH
#undef UID_BASE
#define GPIOG (&test_eth_gpiog)
#define ETH (&test_eth)
#define UID_BASE ((uintptr_t)test_eth_uid)
#undef __HAL_RCC_GPIOA_CLK_ENABLE
#undef __HAL_RCC_GPIOC_CLK_ENABLE
#undef __HAL_RCC_GPIOG_CLK_ENABLE
#undef __HAL_RCC_ETH_CLK_ENABLE
#undef __HAL_RCC_ETH_CLK_DISABLE
#undef __HAL_RCC_SYSCFG_CLK_ENABLE
#define __HAL_RCC_GPIOA_CLK_ENABLE() test_eth_gpioa_clk_enable()
#define __HAL_RCC_GPIOC_CLK_ENABLE() test_eth_gpioc_clk_enable()
#define __HAL_RCC_GPIOG_CLK_ENABLE() test_eth_gpiog_clk_enable()
#define __HAL_RCC_ETH_CLK_ENABLE() test_eth_clk_enable()
#define __HAL_RCC_ETH_CLK_DISABLE() test_eth_clk_disable()
#define __HAL_RCC_SYSCFG_CLK_ENABLE() test_eth_syscfg_clk_enable()
#endif

#ifdef TEST_RTC_CLOCK
extern RCC_TypeDef test_rtc_rcc;
extern PWR_TypeDef test_rtc_pwr;
extern RTC_TypeDef test_rtc_regs;
void test_rtc_pwr_clk_enable(void);
#undef RCC
#undef PWR
#undef RTC
#define RCC (&test_rtc_rcc)
#define PWR (&test_rtc_pwr)
#define RTC (&test_rtc_regs)
#undef __HAL_RCC_PWR_CLK_ENABLE
#define __HAL_RCC_PWR_CLK_ENABLE() test_rtc_pwr_clk_enable()
#endif

#endif
