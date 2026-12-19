/* Derived from ST X-CUBE-SBSFU 2.9.0, adapted for STM32F746NGH6 clean privileged handoff.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#include "main.h"
#include "sfu_mpu_isolation.h"
#include "sfu_low_level.h"
#include "sfu_low_level_security.h"

void MPU_SVC_Handler(uint32_t *args)
{
  uint8_t *p_svc_instruction;
  uint8_t svc_number;

  p_svc_instruction = (uint8_t *)args[6];
  p_svc_instruction -= 2U;
  svc_number = *p_svc_instruction;

  switch (svc_number)
  {
    case 0U:
      SE_SVC_Handler(args);
      break;
    case 1U:
      SFU_MPU_SVC_Handler(args);
      break;
    default:
      HAL_NVIC_SystemReset();
      break;
  }
}

void SFU_MPU_SVC_Handler(uint32_t *args)
{
  switch (args[0])
  {
    case SB_SYSCALL_LAUNCH_APP:
      /* Full reset-like peripheral/clock/NVIC/cache/MPU teardown + VTOR relocation */
      SFU_LL_PrepareForAppLaunch(args[1]);
      /* Return to trusted application Reset_Handler in privileged Thread mode using MSP */
      __set_CONTROL(0U);
      __ISB();
      __enable_irq();
      launch_application(args[1], (uint32_t)jump_to_function);
      break;

    case SB_SYSCALL_RESET:
      HAL_NVIC_SystemReset();
      break;

    case SB_SYSCALL_MPU_CONFIG:
#if defined(SFU_MPU_PROTECT_ENABLE)
      (void)SFU_LL_SECU_SetProtectionMPU(SFU_SECOND_CONFIGURATION);
#endif
      break;

    case SB_SYSCALL_DMA_CONFIG:
#if defined(SFU_DMA_PROTECT_ENABLE)
      (void)SFU_LL_SECU_SetProtectionDMA();
#endif
      break;

    case SB_SYSCALL_SYSTICK_SUSPEND:
      HAL_SuspendTick();
      break;

    default:
      HAL_NVIC_SystemReset();
      break;
  }
}

void SFU_MPU_SysCall(uint32_t syscall, ...)
{
  (void)syscall;
  __ASM volatile("SVC #1");
}

uint32_t SFU_MPU_IsUnprivileged(void)
{
  return ((__get_IPSR() == 0U) && ((__get_CONTROL() & 1U) == 1U));
}

void SFU_MPU_EnterUnprivilegedMode(void)
{
  __set_PSP(__get_MSP());
  __set_MSP(SE_REGION_RAM_STACK_TOP);
  __set_CONTROL(__get_CONTROL() | 3U);
  __ISB();
}
