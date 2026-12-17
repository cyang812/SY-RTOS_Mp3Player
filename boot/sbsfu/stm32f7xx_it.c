#include "main.h"
#include "stm32f7xx_it.h"
#include "sfu_error.h"
#include "sfu_trace.h"

void MemManage_Handler(void)
{
  TRACE_IRQ((uint8_t *)"\r\n[SBSFU] MPU MemManage fault caught -> resetting cleanly\r\n");
  SFU_EXCPT_IrqExceptionHandler(SFU_EXCPT_MEMORY_FAULT);
}

void BusFault_Handler(void)
{
  SFU_EXCPT_IrqExceptionHandler(SFU_EXCPT_HARD_FAULT);
}

void UsageFault_Handler(void)
{
  SFU_EXCPT_IrqExceptionHandler(SFU_EXCPT_HARD_FAULT);
}

void DebugMon_Handler(void)
{
}

void PendSV_Handler(void)
{
}

void SysTick_Handler(void)
{
  HAL_IncTick();
}
