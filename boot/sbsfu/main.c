/* Derived from ST X-CUBE-SBSFU 2.9.0, adapted for STM32F746G-Discovery (HSE 25 MHz -> 216 MHz).
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#include "main.h"
#include "sfu_boot.h"

static void SystemClock_Config(void);
#ifdef SFU_MPU_PROTECT_ENABLE
static void CPU_CACHE_Enable(void);
#endif

int main(void)
{
#ifdef SFU_MPU_PROTECT_ENABLE
  CPU_CACHE_Enable();
#endif

  (void)HAL_Init();
  SystemClock_Config();

  (void)SFU_BOOT_RunSecureBootService();

  SFU_BOOT_ForceReboot();
  for (;;)
  {
  }
}

static void SystemClock_Config(void)
{
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 25U;
  RCC_OscInitStruct.PLL.PLLN = 432U;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 9U;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    for (;;) {}
  }

  if (HAL_PWREx_EnableOverDrive() != HAL_OK)
  {
    for (;;) {}
  }

  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                                RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;
  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_7) != HAL_OK)
  {
    for (;;) {}
  }
}

#ifdef SFU_MPU_PROTECT_ENABLE
static void CPU_CACHE_Enable(void)
{
  SCB_EnableICache();
  SCB_EnableDCache();
}
#endif
