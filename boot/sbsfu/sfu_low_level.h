#ifndef SFU_LOW_LEVEL_H
#define SFU_LOW_LEVEL_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "sfu_def.h"

typedef enum
{
  SFU_CRC_CONFIG_NONE = 0U,
  SFU_CRC_CONFIG_DEFAULT,
  SFU_CRC_CONFIG_16BIT
} SFU_CRC_ConfigTypeDef;

/* STM32F746G-Discovery ST-LINK Virtual COM Port: USART1 PA9 TX / PB7 RX @ 115200 8N1 */
#define SFU_UART                                USART1
#define SFU_UART_CLK_ENABLE()                   __HAL_RCC_USART1_CLK_ENABLE()
#define SFU_UART_CLK_DISABLE()                  __HAL_RCC_USART1_CLK_DISABLE()

#define SFU_UART_TX_AF                          GPIO_AF7_USART1
#define SFU_UART_TX_GPIO_PORT                   GPIOA
#define SFU_UART_TX_PIN                         GPIO_PIN_9
#define SFU_UART_TX_GPIO_CLK_ENABLE()           __HAL_RCC_GPIOA_CLK_ENABLE()

#define SFU_UART_RX_AF                          GPIO_AF7_USART1
#define SFU_UART_RX_GPIO_PORT                   GPIOB
#define SFU_UART_RX_PIN                         GPIO_PIN_7
#define SFU_UART_RX_GPIO_CLK_ENABLE()           __HAL_RCC_GPIOB_CLK_ENABLE()

#define IS_SFU_CRC_CONF(CONF) (((CONF) == SFU_CRC_CONFIG_NONE) || \
                               ((CONF) == SFU_CRC_CONFIG_DEFAULT) || \
                               ((CONF) == SFU_CRC_CONFIG_16BIT))

#define SFU_LL_DummyAccess() do { } while (0)

SFU_ErrorStatus SFU_LL_Init(void);
SFU_ErrorStatus SFU_LL_DeInit(void);
void            SFU_LL_PrepareForAppLaunch(uint32_t vector_table_addr);

SFU_ErrorStatus SFU_LL_CRC_Init(void);
SFU_ErrorStatus SFU_LL_CRC_Config(SFU_CRC_ConfigTypeDef eCRCConfg);
uint32_t        SFU_LL_CRC_Calculate(uint32_t pBuffer[], uint32_t BufferLength);

SFU_ErrorStatus SFU_LL_UART_Init(void);
SFU_ErrorStatus SFU_LL_UART_DeInit(void);
SFU_ErrorStatus SFU_LL_UART_Transmit(uint8_t *pData, uint16_t DataLength, uint32_t Timeout);
SFU_ErrorStatus SFU_LL_UART_Receive(uint8_t *pData, uint16_t DataLength, uint32_t Timeout);
SFU_ErrorStatus SFU_LL_UART_Flush(void);

void            SFU_LL_UART_MspInit(UART_HandleTypeDef *huart);
void            SFU_LL_UART_MspDeInit(UART_HandleTypeDef *huart);

SFU_ErrorStatus SFU_LL_Buffer_in_ram(void *pBuff, uint32_t Length);
SFU_ErrorStatus SFU_LL_BufferCheck_in_se_ram(const void *pBuff, uint32_t length);

#ifdef __cplusplus
}
#endif

#endif /* SFU_LOW_LEVEL_H */
