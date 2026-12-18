/* Derived from ST X-CUBE-SBSFU 2.9.0, adapted for STM32F746NGH6 learning profile.
 * Preserves SWD and RDP Level 0; NEVER modifies option bytes or starts IWDG implicitly.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#include "main.h"
#include "sfu_low_level_security.h"
#include "sfu_low_level_flash_int.h"
#include "sfu_low_level.h"
#include "sfu_trace.h"
#include "sfu_boot.h"
#include "sfu_fsm_states.h"
#include "sfu_error.h"
#include "sfu_mpu_isolation.h"
#include "sbsfu_update.h"

#if defined(__ICCARM__)
#pragma message("F746 LEARNING PROFILE: RDP=0 WRP=inspect-only IWDG=off DAP=preserved MPU=on")
#endif

typedef struct
{
  uint8_t  Number;
  uint32_t BaseAddress;
  uint8_t  Size;
  uint8_t  AccessPermission;
  uint8_t  DisableExec;
  uint8_t  SubRegionDisable;
  uint8_t  Tex;
  uint8_t  Cacheable;
  uint8_t  Bufferable;
} SFU_MPU_InitTypeDef;

static const SFU_MPU_InitTypeDef MpuAreas[] =
{
  { SFU_PROTECT_MPU_EXEC_SE_RGNV,  SFU_PROTECT_MPU_EXEC_SE_START,  SFU_PROTECT_MPU_EXEC_SE_SIZE,
    SFU_PROTECT_MPU_EXEC_SE_PERM,  SFU_PROTECT_MPU_EXEC_SE_EXECV,  SFU_PROTECT_MPU_EXEC_SE_SREG,
    SFU_PROTECT_MPU_EXEC_SE_TEXV,  SFU_PROTECT_MPU_EXEC_SE_C,      SFU_PROTECT_MPU_EXEC_SE_B },
  { SFU_PROTECT_MPU_SRAM_SE_RGNV,  SFU_PROTECT_MPU_SRAM_SE_START,  SFU_PROTECT_MPU_SRAM_SE_SIZE,
    SFU_PROTECT_MPU_SRAM_SE_PERM,  SFU_PROTECT_MPU_SRAM_SE_EXECV,  SFU_PROTECT_MPU_SRAM_SE_SREG,
    SFU_PROTECT_MPU_SRAM_SE_TEXV,  SFU_PROTECT_MPU_SRAM_SE_C,      SFU_PROTECT_MPU_SRAM_SE_B },
  { SFU_PROTECT_MPU_SRAMACC_RGNV,  SFU_PROTECT_MPU_SRAMACC_START,  SFU_PROTECT_MPU_SRAMACC_SIZE,
    SFU_PROTECT_MPU_SRAMACC_PERM,  SFU_PROTECT_MPU_SRAMACC_EXECV,  SFU_PROTECT_MPU_SRAMACC_SREG,
    SFU_PROTECT_MPU_SRAMACC_TEXV,  SFU_PROTECT_MPU_SRAMACC_C,      SFU_PROTECT_MPU_SRAMACC_B },
  { SFU_PROTECT_MPU_HEADER_RGNV,   SFU_PROTECT_MPU_HEADER_START,   SFU_PROTECT_MPU_HEADER_SIZE,
    SFU_PROTECT_MPU_HEADER_PERM,   SFU_PROTECT_MPU_HEADER_EXECV,   SFU_PROTECT_MPU_HEADER_SREG,
    SFU_PROTECT_MPU_HEADER_TEXV,   SFU_PROTECT_MPU_HEADER_C,       SFU_PROTECT_MPU_HEADER_B },
  { SFU_PROTECT_MPU_FLASHEXE_RGNV, SFU_PROTECT_MPU_FLASHEXE_START, SFU_PROTECT_MPU_FLASHEXE_SIZE,
    SFU_PROTECT_MPU_FLASHEXE_PERM, SFU_PROTECT_MPU_FLASHEXE_EXECV, SFU_PROTECT_MPU_FLASHEXE_SREG,
    SFU_PROTECT_MPU_FLASHEXE_TEXV, SFU_PROTECT_MPU_FLASHEXE_C,     SFU_PROTECT_MPU_FLASHEXE_B },
  { SFU_PROTECT_MPU_FLASHACC_RGNV, SFU_PROTECT_MPU_FLASHACC_START, SFU_PROTECT_MPU_FLASHACC_SIZE,
    SFU_PROTECT_MPU_FLASHACC_PERM, SFU_PROTECT_MPU_FLASHACC_EXECV, SFU_PROTECT_MPU_FLASHACC_SREG,
    SFU_PROTECT_MPU_FLASHACC_TEXV, SFU_PROTECT_MPU_FLASHACC_C,     SFU_PROTECT_MPU_FLASHACC_B },
  { SFU_PROTECT_MPU_PERIPH_1_RGNV, SFU_PROTECT_MPU_PERIPH_1_START, SFU_PROTECT_MPU_PERIPH_1_SIZE,
    SFU_PROTECT_MPU_PERIPH_1_PERM, SFU_PROTECT_MPU_PERIPH_1_EXECV, SFU_PROTECT_MPU_PERIPH_1_SREG,
    SFU_PROTECT_MPU_PERIPH_1_TEXV, SFU_PROTECT_MPU_PERIPH_1_C,     SFU_PROTECT_MPU_PERIPH_1_B },
  { SFU_PROTECT_MPU_PERIPH_2_RGNV, SFU_PROTECT_MPU_PERIPH_2_START, SFU_PROTECT_MPU_PERIPH_2_SIZE,
    SFU_PROTECT_MPU_PERIPH_2_PERM, SFU_PROTECT_MPU_PERIPH_2_EXECV, SFU_PROTECT_MPU_PERIPH_2_SREG,
    SFU_PROTECT_MPU_PERIPH_2_TEXV, SFU_PROTECT_MPU_PERIPH_2_C,     SFU_PROTECT_MPU_PERIPH_2_B }
};

static SFU_ErrorStatus MPU_CheckConfig(const MPU_Region_InitTypeDef *pMPUInitStruct)
{
  uint32_t mpu_rasr = 0UL;
  MPU->RNR = pMPUInitStruct->Number;
  mpu_rasr |= (((uint32_t)pMPUInitStruct->DisableExec      << MPU_RASR_XN_Pos)     & MPU_RASR_XN_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->AccessPermission << MPU_RASR_AP_Pos)     & MPU_RASR_AP_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->TypeExtField     << MPU_RASR_TEX_Pos)    & MPU_RASR_TEX_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->IsShareable      << MPU_RASR_S_Pos)      & MPU_RASR_S_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->IsCacheable      << MPU_RASR_C_Pos)      & MPU_RASR_C_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->IsBufferable     << MPU_RASR_B_Pos)      & MPU_RASR_B_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->SubRegionDisable << MPU_RASR_SRD_Pos)    & MPU_RASR_SRD_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->Size             << MPU_RASR_SIZE_Pos)   & MPU_RASR_SIZE_Msk);
  mpu_rasr |= (((uint32_t)pMPUInitStruct->Enable           << MPU_RASR_ENABLE_Pos) & MPU_RASR_ENABLE_Msk);
  return (((MPU->RBAR & MPU_RBAR_ADDR_Msk) == pMPUInitStruct->BaseAddress) && (MPU->RASR == mpu_rasr))
           ? SFU_SUCCESS : SFU_ERROR;
}

/* Read-only F746 option-byte inspection: NEVER writes RDP/WRP/USER option bytes */
SFU_ErrorStatus SFU_LL_SECU_CheckApplyStaticProtections(void)
{
  FLASH_OBProgramInitTypeDef ob = {0};

  HAL_FLASHEx_OBGetConfig(&ob);

  /* Require software-start IWDG (no unexpected hardware-permanently-running watchdog) */
  if ((ob.USERConfig & OB_IWDG_SW) != OB_IWDG_SW)
  {
    TRACE("\r\n[SBSFU] ERROR: Hardware-start IWDG option byte detected (OB_IWDG_HW); learning profile requires OB_IWDG_SW");
    return SFU_ERROR;
  }

  /* Advance static protection flow control cleanly without touching option bytes */
  FLOW_CONTROL_STEP(uFlowProtectValue, FLOW_STEP_UBE, FLOW_CTRL_UBE);
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_SECU_CheckApplyRuntimeProtections(uint8_t uStep)
{
  SFU_ErrorStatus e_ret_status = SFU_SUCCESS;

  if (uStep == SFU_INITIAL_CONFIGURATION)
  {
    if (SFU_LL_SECU_SetProtectionMPU(uStep) != SFU_SUCCESS)
    {
      e_ret_status = SFU_ERROR;
    }
    if ((e_ret_status == SFU_SUCCESS) && (SFU_LL_SECU_SetProtectionDMA() != SFU_SUCCESS))
    {
      e_ret_status = SFU_ERROR;
    }
  }
  else
  {
    SFU_MPU_SysCall((uint32_t)SB_SYSCALL_MPU_CONFIG);
    SFU_MPU_SysCall((uint32_t)SB_SYSCALL_DMA_CONFIG);
  }
  return e_ret_status;
}

void SFU_LL_SECU_GetResetSources(SFU_RESET_IdTypeDef *peResetpSourceId)
{
  if ((__HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) != RESET) || (__HAL_RCC_GET_FLAG(RCC_FLAG_WWDGRST) != RESET))
  {
    *peResetpSourceId = SFU_RESET_WDG_RESET;
  }
  else if (__HAL_RCC_GET_FLAG(RCC_FLAG_LPWRRST) != RESET)
  {
    *peResetpSourceId = SFU_RESET_LOW_POWER;
  }
  else if (__HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST) != RESET)
  {
    *peResetpSourceId = SFU_RESET_SW_RESET;
  }
  else if (__HAL_RCC_GET_FLAG(RCC_FLAG_PINRST) != RESET)
  {
    *peResetpSourceId = SFU_RESET_HW_RESET;
  }
  else
  {
    *peResetpSourceId = SFU_RESET_UNKNOWN;
  }
}

void SFU_LL_SECU_ClearResetSources(void)
{
  __HAL_RCC_CLEAR_RESET_FLAGS();
}

SFU_ErrorStatus SFU_LL_SECU_IWDG_Refresh(void)
{
  /* Default learning profile deliberately does not start IWDG */
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_SECU_SetProtectionMPU_UserApp(void)
{
  /* Privileged trusted-app handoff tears down boot MPU cleanly in SFU_LL_PrepareForAppLaunch() */
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_SECU_SetProtectionMPU(uint8_t uStep)
{
  uint8_t idx;
  MPU_Region_InitTypeDef mpu = {0};

  SCB->ITCMCR &= ~SCB_ITCMCR_EN_Msk;

  for (idx = 0U; idx < (uint8_t)(sizeof(MpuAreas) / sizeof(MpuAreas[0])); idx++)
  {
    mpu.Enable           = MPU_REGION_ENABLE;
    mpu.Number           = MpuAreas[idx].Number;
    mpu.BaseAddress      = MpuAreas[idx].BaseAddress;
    mpu.Size             = MpuAreas[idx].Size;
    mpu.SubRegionDisable = MpuAreas[idx].SubRegionDisable;
    mpu.AccessPermission = MpuAreas[idx].AccessPermission;
    mpu.DisableExec      = MpuAreas[idx].DisableExec;
    mpu.IsShareable      = MPU_ACCESS_NOT_SHAREABLE;
    mpu.IsBufferable     = MpuAreas[idx].Bufferable;
    mpu.IsCacheable      = MpuAreas[idx].Cacheable;
    mpu.TypeExtField     = MpuAreas[idx].Tex;

    if (uStep == SFU_INITIAL_CONFIGURATION)
    {
      HAL_MPU_ConfigRegion(&mpu);
    }
    else if (MPU_CheckConfig(&mpu) != SFU_SUCCESS)
    {
      return SFU_ERROR;
    }
  }

  if (uStep == SFU_INITIAL_CONFIGURATION)
  {
    HAL_MPU_Enable(MPU_HARDFAULT_NMI);
    SCB->SHCSR |= SCB_SHCSR_MEMFAULTENA_Msk;
    __DSB();
    __ISB();
    /* Purge any speculative D-Cache lines over the active slot once in privileged mode;
       Regions 2 & 4 now keep 0x08040000..0x080FFFFF Normal Non-Cacheable for the rest of boot. */
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
    {
      SCB_InvalidateDCache_by_Addr((uint32_t *)SBSFU_ACTIVE_BASE, (int32_t)SBSFU_ACTIVE_BYTES);
    }
  }
  else
  {
    if ((MPU->CTRL != (MPU_HARDFAULT_NMI | MPU_CTRL_ENABLE_Msk)) ||
        ((SCB->SHCSR & SCB_SHCSR_MEMFAULTENA_Msk) != SCB_SHCSR_MEMFAULTENA_Msk))
    {
      return SFU_ERROR;
    }
  }

  FLOW_CONTROL_STEP(uFlowProtectValue, FLOW_STEP_MPU, FLOW_CTRL_MPU);
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_SECU_SetProtectionDMA(void)
{
  __HAL_RCC_DMA1_CLK_DISABLE();
  __HAL_RCC_DMA2_CLK_DISABLE();
  __HAL_RCC_DMA2D_CLK_DISABLE();
  __HAL_RCC_ETHMAC_CLK_DISABLE();
  __HAL_RCC_USB_OTG_HS_CLK_DISABLE();
  __HAL_RCC_USB_OTG_FS_CLK_DISABLE();
  __HAL_RCC_LTDC_CLK_DISABLE();
  FLOW_CONTROL_STEP(uFlowProtectValue, FLOW_STEP_DMA, FLOW_CTRL_DMA);
  return SFU_SUCCESS;
}

void SFU_LL_SECU_PrintProtectionReport(void)
{
  FLASH_OBProgramInitTypeDef ob = {0};
  const char *rdp_label;
  HAL_FLASHEx_OBGetConfig(&ob);
  if (ob.RDPLevel == OB_RDP_LEVEL_0)
  {
    rdp_label = "L0 (SWD preserved)";
  }
  else if (ob.RDPLevel == OB_RDP_LEVEL_2)
  {
    rdp_label = "L2 (LOCKED)";
  }
  else
  {
    rdp_label = "L1";
  }
  TRACE("\r\n[SBSFU] profile=learning (NOT production hardened; SWD preserved, IWDG off, OB read-only)");
  TRACE("\r\n[SBSFU] OB: RDP=0x%02lx (%s) WRP_mask=0x%04lx USER=0x%02lx IWDG=%s",
        (unsigned long)ob.RDPLevel, rdp_label,
        (unsigned long)(ob.WRPSector & 0xFFFFU),
        (unsigned long)(ob.USERConfig & 0xFFU),
        ((ob.USERConfig & OB_IWDG_SW) == OB_IWDG_SW) ? "SW" : "HW");
  TRACE("\r\n[SBSFU] MPU: SE_ROM=0x%08lx..0x%08lx(PRIV_RO) SE_RAM=0x%08lx..0x%08lx(PRIV_RW) HDR=0x%08lx(PRIV_RW)",
        (unsigned long)SE_CODE_REGION_ROM_START, (unsigned long)SE_CODE_REGION_ROM_END,
        (unsigned long)SE_REGION_RAM_START, (unsigned long)SE_REGION_RAM_END,
        (unsigned long)SLOT_ACTIVE_1_HEADER);
  TRACE("\r\n[SBSFU] floor=%u pending=%u ready=%u faulted=%u",
        (unsigned)sbsfu_versions.minimum_version,
        sbsfu_versions.pending ? 1U : 0U,
        sbsfu_versions.ready ? 1U : 0U,
        sbsfu_update_faulted() ? 1U : 0U);
}

/* Controlled, reset-recoverable MPU isolation demonstration:
   Unprivileged SBSFU attempts to read privileged SE RAM (MPU Region 6 -> MemManage fault -> clean reset). */
void SFU_LL_SECU_RunMpuExercise(void)
{
  volatile uint32_t probe;
  TRACE("\r\n[SBSFU] MPU exercise: attempting unprivileged read of SE_RAM 0x%08lx (expect MemManage fault + reset)...",
        (unsigned long)SE_REGION_RAM_START);
  probe = *(const volatile uint32_t *)SE_REGION_RAM_START;
  TRACE("\r\n[SBSFU] MPU exercise UNEXPECTEDLY succeeded (val=0x%08lx)!", (unsigned long)probe);
}
