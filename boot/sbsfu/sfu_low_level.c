/* Derived from ST X-CUBE-SBSFU 2.9.0, adapted for STM32F746G-Discovery.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#define SFU_LOW_LEVEL_C

#include "main.h"
#include "sfu_low_level.h"
#include "sbsfu_qspi.h"

#define F746_RAM_END UINT32_C(0x2004FFFF)

static UART_HandleTypeDef UartHandle;
static CRC_HandleTypeDef  CrcHandle;

SFU_ErrorStatus SFU_LL_Init(void)
{
  return SFU_LL_CRC_Init();
}

SFU_ErrorStatus SFU_LL_DeInit(void)
{
  /* Note: peripheral clock/RCC teardown runs in privileged SB_SYSCALL_LAUNCH_APP
     via SFU_LL_PrepareForAppLaunch() so unprivileged code never touches RCC. */
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_CRC_Init(void)
{
  __HAL_RCC_CRC_CLK_ENABLE();
  return SFU_LL_CRC_Config(SFU_CRC_CONFIG_DEFAULT);
}

SFU_ErrorStatus SFU_LL_CRC_Config(SFU_CRC_ConfigTypeDef eCRCConfg)
{
  CrcHandle.Instance = CRC;
  CrcHandle.Init.InputDataInversionMode = CRC_INPUTDATA_INVERSION_NONE;
  CrcHandle.Init.OutputDataInversionMode = CRC_OUTPUTDATA_INVERSION_DISABLE;

  switch (eCRCConfg)
  {
    case SFU_CRC_CONFIG_DEFAULT:
      CrcHandle.Init.DefaultPolynomialUse = DEFAULT_POLYNOMIAL_ENABLE;
      CrcHandle.Init.DefaultInitValueUse = DEFAULT_INIT_VALUE_ENABLE;
      CrcHandle.InputDataFormat = CRC_INPUTDATA_FORMAT_WORDS;
      break;

    case SFU_CRC_CONFIG_16BIT:
      CrcHandle.Init.DefaultPolynomialUse = DEFAULT_POLYNOMIAL_DISABLE;
      CrcHandle.Init.GeneratingPolynomial = 0x1021U;
      CrcHandle.Init.CRCLength = CRC_POLYLENGTH_16B;
      CrcHandle.Init.DefaultInitValueUse = DEFAULT_INIT_VALUE_DISABLE;
      CrcHandle.Init.InitValue = 0U;
      CrcHandle.InputDataFormat = CRC_INPUTDATA_FORMAT_BYTES;
      break;

    default:
      return SFU_ERROR;
  }

  return (HAL_CRC_Init(&CrcHandle) == HAL_OK) ? SFU_SUCCESS : SFU_ERROR;
}

uint32_t SFU_LL_CRC_Calculate(uint32_t pBuffer[], uint32_t BufferLength)
{
  return HAL_CRC_Calculate(&CrcHandle, pBuffer, BufferLength);
}

SFU_ErrorStatus SFU_LL_UART_Init(void)
{
  RCC_PeriphCLKInitTypeDef clocks = {0};

  clocks.PeriphClockSelection = RCC_PERIPHCLK_USART1;
  clocks.Usart1ClockSelection = RCC_USART1CLKSOURCE_PCLK2;
  if (HAL_RCCEx_PeriphCLKConfig(&clocks) != HAL_OK)
  {
    return SFU_ERROR;
  }

  UartHandle.Instance = SFU_UART;
  UartHandle.Init.BaudRate = 115200U;
  UartHandle.Init.WordLength = UART_WORDLENGTH_8B;
  UartHandle.Init.StopBits = UART_STOPBITS_1;
  UartHandle.Init.Parity = UART_PARITY_NONE;
  UartHandle.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  UartHandle.Init.Mode = UART_MODE_RX | UART_MODE_TX;
  UartHandle.Init.OverSampling = UART_OVERSAMPLING_16;
  UartHandle.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  UartHandle.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_RXOVERRUNDISABLE_INIT;
  UartHandle.AdvancedInit.OverrunDisable = UART_ADVFEATURE_OVERRUN_DISABLE;
  return (HAL_UART_Init(&UartHandle) == HAL_OK) ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus SFU_LL_UART_DeInit(void)
{
  if (UartHandle.Instance != NULL)
  {
    uint32_t wait = 0U;
    while (((UartHandle.Instance->ISR & USART_ISR_TC) == 0U) && (wait < 100000U))
    {
      wait++;
    }
    (void)HAL_UART_DeInit(&UartHandle);
  }
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_UART_Transmit(uint8_t *pData, uint16_t DataLength, uint32_t Timeout)
{
  if (pData == NULL)
  {
    return SFU_ERROR;
  }
  return (HAL_UART_Transmit(&UartHandle, pData, DataLength, Timeout) == HAL_OK) ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus SFU_LL_UART_Receive(uint8_t *pData, uint16_t DataLength, uint32_t Timeout)
{
  if (pData == NULL)
  {
    return SFU_ERROR;
  }
  return (HAL_UART_Receive(&UartHandle, pData, DataLength, Timeout) == HAL_OK) ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus SFU_LL_UART_Flush(void)
{
  __HAL_UART_FLUSH_DRREGISTER(&UartHandle);
  return SFU_SUCCESS;
}

void SFU_LL_UART_MspInit(UART_HandleTypeDef *huart)
{
  GPIO_InitTypeDef gpio = {0};
  if (huart->Instance == SFU_UART)
  {
    SFU_UART_TX_GPIO_CLK_ENABLE();
    SFU_UART_RX_GPIO_CLK_ENABLE();
    SFU_UART_CLK_ENABLE();

    gpio.Pin = SFU_UART_TX_PIN;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = SFU_UART_TX_AF;
    HAL_GPIO_Init(SFU_UART_TX_GPIO_PORT, &gpio);

    gpio.Pin = SFU_UART_RX_PIN;
    gpio.Alternate = SFU_UART_RX_AF;
    HAL_GPIO_Init(SFU_UART_RX_GPIO_PORT, &gpio);
  }
}

void SFU_LL_UART_MspDeInit(UART_HandleTypeDef *huart)
{
  if (huart->Instance == SFU_UART)
  {
    HAL_GPIO_DeInit(SFU_UART_TX_GPIO_PORT, SFU_UART_TX_PIN);
    HAL_GPIO_DeInit(SFU_UART_RX_GPIO_PORT, SFU_UART_RX_PIN);
    __HAL_RCC_USART1_FORCE_RESET();
    __HAL_RCC_USART1_RELEASE_RESET();
    SFU_UART_CLK_DISABLE();
  }
}

/* Privileged reset-like handoff cleanup before jumping to trusted application Reset_Handler */
void SFU_LL_PrepareForAppLaunch(uint32_t vector_table_addr)
{
  uint32_t i;

  /* 1. Flush and tear down boot-owned peripherals (UART, QSPI, CRC, LED/Button GPIO) */
  (void)SFU_LL_UART_DeInit();
  sbsfu_qspi_deinit();
  (void)HAL_CRC_DeInit(&CrcHandle);
  __HAL_RCC_CRC_CLK_DISABLE();
  HAL_GPIO_DeInit(SFU_LED_GPIO_PORT, SFU_LED_PIN | SFU_BTN_PIN);

  /* 2. Restore reset-like HSI clock state FIRST (HAL_RCC_DeInit() calls HAL_InitTick(),
        which re-enables SysTick; SysTick/NVIC MUST be disabled strictly AFTER this call!) */
  __disable_irq();
  (void)HAL_RCC_DeInit();
  __HAL_FLASH_SET_LATENCY(FLASH_LATENCY_0);

  /* 3. Stop SysTick and clear all NVIC enables & pending flags after clock teardown */
  SysTick->CTRL = 0U;
  SysTick->LOAD = 0U;
  SysTick->VAL  = 0U;
  for (i = 0U; i < 8U; i++)
  {
    NVIC->ICER[i] = 0xFFFFFFFFUL;
    NVIC->ICPR[i] = 0xFFFFFFFFUL;
  }
  SCB->ICSR = SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk;

  /* 4. Clean/invalidate/disable caches and clear boot MPU regions */
  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    SCB_CleanInvalidateDCache();
    SCB_DisableDCache();
  }
  if ((SCB->CCR & SCB_CCR_IC_Msk) != 0U)
  {
    SCB_InvalidateICache();
    SCB_DisableICache();
  }

  HAL_MPU_Disable();
  for (i = 0U; i < 8U; i++)
  {
    MPU->RNR  = i;
    MPU->RBAR = 0U;
    MPU->RASR = 0U;
  }

  /* 5. Point VTOR at relocated application vector table (0x08040400) */
  SCB->VTOR = vector_table_addr;
  __DSB();
  __ISB();
}

SFU_ErrorStatus SFU_LL_Buffer_in_ram(void *pBuff, uint32_t Length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + Length - 1U;
  if ((Length != 0U) && (!((0xFFFFFFFFUL - addr_start) < Length)) &&
      (addr_start >= RAMDTCM_BASE) && (addr_end <= F746_RAM_END))
  {
    return SFU_SUCCESS;
  }
  return SFU_ERROR;
}

SFU_ErrorStatus SFU_LL_BufferCheck_in_se_ram(const void *pBuff, uint32_t length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + length - 1U;
  if ((length != 0U) && (!((0xFFFFFFFFUL - addr_start) < length)) &&
      (addr_start >= SE_REGION_RAM_START) && (addr_end <= SE_REGION_RAM_END))
  {
    return SFU_SUCCESS;
  }
  return SFU_ERROR;
}
