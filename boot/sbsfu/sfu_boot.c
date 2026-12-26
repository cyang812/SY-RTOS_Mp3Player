/* Derived from ST X-CUBE-SBSFU 2.9.0 sfu_boot.c, adapted for STM32F746G-Discovery:
 * - Connects durable QSPI version floor (sbsfu_update_init / sbsfu_qspi_meta_io)
 * - Protects valid pending-install retained candidate from loader erase
 * - Bounds repeated flash/metadata failures into an explicit recovery error (no infinite loops)
 * - Allows button-entered UART download abort/retry without erasing a valid active application
 * - Observable lifecycle logs (profile, receive, authenticate, version reject, install, verify, launch, recovery)
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#define SFU_BOOT_C

#include <string.h>
#include "sfu_boot.h"
#include "sfu_loader.h"
#include "sfu_low_level_security.h"
#include "sfu_low_level_flash_int.h"
#include "sfu_low_level.h"
#include "sfu_fsm_states.h"
#include "sfu_error.h"
#include "stm32f7xx_it.h"
#include "sfu_trace.h"
#include "se_def.h"
#include "se_interface_bootloader.h"
#include "sfu_new_image.h"
#include "sfu_fwimg_services.h"
#include "sfu_fwimg_internal.h"
#include "sfu_mpu_isolation.h"
#include "sbsfu_qspi.h"
#include "sbsfu_update.h"

#if defined(__has_include)
#if __has_include("app_version_gen.h")
#include "app_version_gen.h"
#endif
#endif
#ifndef SBSFU_BUILD_HOST
#define SBSFU_BUILD_HOST "local"
#endif

#define SBSFU_RETRY_MAGIC        UINT32_C(0x53465254)
#define SBSFU_MAX_BOOT_RETRIES   3U

typedef struct
{
  SFU_BOOT_StateMachineTypeDef PrevState;
  SFU_BOOT_StateMachineTypeDef CurrState;
} SFU_BOOT_StateMachineContextTypeDef;

typedef struct
{
  uint32_t magic;
  uint32_t failures;
  uint32_t complement;
} SbsfuRetryCounter;

#if defined(__ICCARM__)
__no_init static SbsfuRetryCounter boot_retry;
#else
static SbsfuRetryCounter boot_retry;
#endif

#define SFU_STATE_INITIAL SFU_STATE_CHECK_STATUS_ON_RESET

#define SFU_SET_SM_IF_CURR_STATE(Status, SM_STATE_OK, SM_STATE_FAILURE) \
  do {                                                                  \
    m_StateMachineContext.PrevState = m_StateMachineContext.CurrState;  \
    m_StateMachineContext.CurrState = ((Status) == SFU_SUCCESS) ? (SM_STATE_OK) : (SM_STATE_FAILURE); \
  } while (0)

#define SFU_SET_SM_CURR_STATE(NewState)                                 \
  do {                                                                  \
    m_StateMachineContext.PrevState = m_StateMachineContext.CurrState;  \
    m_StateMachineContext.CurrState = (NewState);                       \
  } while (0)

static __IO SFU_BOOT_StateMachineContextTypeDef m_StateMachineContext = {
  SFU_STATE_INITIAL, SFU_STATE_INITIAL
};

static uint32_t m_DwlSlotToInstall = SLOT_INACTIVE;
static uint32_t m_ActiveSlotToResume = SLOT_INACTIVE;
static uint32_t m_ActiveSlotToRollback = SLOT_INACTIVE;
static uint32_t m_ActiveSlotToExecute = SLOT_INACTIVE;
static uint32_t m_UserRequestedDownload = 0U;

uint32_t initialDeviceStatusCheck;
uint32_t uFlowProtectValue = FLOW_CTRL_INIT_VALUE;
uint32_t uFlowCryptoValue  = FLOW_CTRL_INIT_VALUE;

static SFU_ErrorStatus SFU_BOOT_Init(void);
static SFU_ErrorStatus SFU_BOOT_DeInit(void);
static void SFU_BOOT_BspConfiguration(void);
static SFU_ErrorStatus SFU_BOOT_SM_Run(void);
static void SFU_BOOT_SM_CheckStatusOnReset(void);
static void SFU_BOOT_SM_CheckNewFwToDownload(void);
static void SFU_BOOT_SM_DownloadNewUserFw(void);
static void SFU_BOOT_SM_CheckUserFwStatus(void);
static void SFU_BOOT_SM_VerifyUserFwSignature(void);
static void SFU_BOOT_SM_ExecuteUserFw(void);
static void SFU_BOOT_SM_HandleCriticalFailure(void);
static void SFU_BOOT_SM_RebootStateMachine(void);
static void SFU_BOOT_SM_InstallNewUserFw(void);
static void SFU_BOOT_SM_ResumeInstallNewUserFw(void);
static void SFU_BOOT_SM_RollbackInstallPrevUserFw(void);
static SFU_ErrorStatus SFU_BOOT_SystemSecurity_Config(void);
static SFU_ErrorStatus SFU_BOOT_CheckApplySecurityProtections(void);
static SFU_ErrorStatus SFU_BOOT_SecuritySafetyCheck(void);
static void SFU_BOOT_ManageResetSources(void);

static void retry_counter_reset(void)
{
  boot_retry.magic = SBSFU_RETRY_MAGIC;
  boot_retry.failures = 0U;
  boot_retry.complement = ~0U;
}

static uint32_t retry_counter_increment(void)
{
  if ((boot_retry.magic != SBSFU_RETRY_MAGIC) || (boot_retry.complement != ~boot_retry.failures))
  {
    retry_counter_reset();
  }
  boot_retry.failures++;
  boot_retry.complement = ~boot_retry.failures;
  return boot_retry.failures;
}

static void enter_fatal_recovery_halt(const char *reason)
{
  TRACE("\r\n[SBSFU] RECOVERY ERROR: %s", reason);
  TRACE("\r\n[SBSFU] System halted safely (no unverified launch, no endless reboot loop). Reset or reprovision via SWD.\r\n");
  for (;;)
  {
    BSP_LED_Toggle(SFU_STATUS_LED);
    HAL_Delay(250U);
  }
}

SFU_BOOT_InitErrorTypeDef SFU_BOOT_RunSecureBootService(void)
{
  SFU_BOOT_InitErrorTypeDef e_ret_code = SFU_BOOT_INIT_ERROR;

  if (SE_Startup() == SE_SUCCESS)
  {
    if (SFU_BOOT_SystemSecurity_Config() == SFU_SUCCESS)
    {
      SFU_BOOT_BspConfiguration();
      if (SFU_BOOT_Init() == SFU_SUCCESS)
      {
        (void)SFU_BOOT_SM_Run();
      }
      else
      {
        e_ret_code = SFU_BOOT_INIT_FAIL;
      }
    }
    else
    {
      e_ret_code = SFU_BOOT_SECIPS_CFG_FAIL;
    }
  }
  else
  {
    e_ret_code = SFU_BOOT_SECENG_INIT_FAIL;
  }
  return e_ret_code;
}

void SFU_BOOT_ForceReboot(void)
{
  TRACE("\r\n[SBSFU] rebooting...\r\n");
  HAL_Delay(20U);
  if (0U != SFU_MPU_IsUnprivileged())
  {
    SFU_MPU_SysCall((uint32_t)SB_SYSCALL_RESET);
  }
  else
  {
    NVIC_SystemReset();
  }
}

static SFU_ErrorStatus SFU_BOOT_Init(void)
{
  SE_StatusTypeDef e_se_status;

  initialDeviceStatusCheck = 1U;
  m_UserRequestedDownload = 0U;

  if (SFU_LL_Init() != SFU_SUCCESS)
  {
    return SFU_ERROR;
  }
  if (SFU_LL_FLASH_Init() != SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] ERROR: QSPI/Flash init failed");
    return SFU_ERROR;
  }
  if (SFU_COM_Init() != SFU_SUCCESS)
  {
    return SFU_ERROR;
  }
  if (SFU_LOADER_Init() != SFU_SUCCESS)
  {
    return SFU_ERROR;
  }
  if (SFU_EXCPT_Init() != SFU_SUCCESS)
  {
    return SFU_ERROR;
  }
  if (SFU_IMG_InitImageHandling() != SFU_IMG_INIT_OK)
  {
    TRACE("\r\n[SBSFU] ERROR: slot/MPU alignment check failed");
    return SFU_ERROR;
  }

  TRACE("\r\n\r\n======================================================================");
  TRACE("\r\n= STM32F746G-Discovery X-CUBE-SBSFU 2.9.0 (ECDSA-P256 / NO-SWAP)     =");
  TRACE("\r\n= built=%s %s host=%s", __DATE__, __TIME__, SBSFU_BUILD_HOST);
  TRACE("\r\n======================================================================");

  if (SE_Init(&e_se_status, SystemCoreClock) != SE_SUCCESS)
  {
    TRACE("\r\n[SBSFU] ERROR: Secure Engine init failed (se_status=0x%lx)", (unsigned long)e_se_status);
    return SFU_ERROR;
  }
  TRACE("\r\n[SBSFU] Secure Engine initialized");

  /* Open persistent QSPI version-floor journal before checking images or entering recovery */
  if (sbsfu_update_init(sbsfu_qspi_meta_io()) != SFU_SUCCESS)
  {
    SFU_LL_SECU_PrintProtectionReport();
    enter_fatal_recovery_halt("version floor journal missing or corrupt (initial SWD floor provisioning required)");
  }

  SFU_LL_SECU_PrintProtectionReport();
  return SFU_SUCCESS;
}

static SFU_ErrorStatus SFU_BOOT_DeInit(void)
{
  (void)SFU_EXCPT_DeInit();
  (void)SFU_LOADER_DeInit();
  return SFU_LL_DeInit();
}

static void SFU_BOOT_BspConfiguration(void)
{
  BSP_LED_Init(SFU_STATUS_LED);
  BUTTON_INIT();
}

static SFU_ErrorStatus SFU_BOOT_SM_Run(void)
{
  SFU_ErrorStatus e_ret_status = SFU_SUCCESS;
  void (*fnStateMachineFunction)(void);
  static void (*const fnStateMachineTable[])(void) = {
    SFU_BOOT_SM_CheckStatusOnReset,
    SFU_BOOT_SM_CheckNewFwToDownload,
    SFU_BOOT_SM_DownloadNewUserFw,
    SFU_BOOT_SM_CheckUserFwStatus,
    SFU_BOOT_SM_InstallNewUserFw,
    SFU_BOOT_SM_VerifyUserFwSignature,
    SFU_BOOT_SM_ExecuteUserFw,
    SFU_BOOT_SM_ResumeInstallNewUserFw,
    SFU_BOOT_SM_RollbackInstallPrevUserFw,
    SFU_BOOT_SM_HandleCriticalFailure,
    SFU_BOOT_SM_RebootStateMachine
  };

  while (e_ret_status == SFU_SUCCESS)
  {
    if (SFU_BOOT_SecuritySafetyCheck() == SFU_SUCCESS)
    {
      fnStateMachineFunction = fnStateMachineTable[(uint8_t)m_StateMachineContext.CurrState];
      fnStateMachineFunction();
    }
    else
    {
      e_ret_status = SFU_ERROR;
    }
  }

  SFU_EXCPT_SetError(SFU_EXCPT_UNKNOWN);
  SFU_BOOT_ForceReboot();
  return e_ret_status;
}

static void SFU_BOOT_SM_CheckStatusOnReset(void)
{
  TRACE("\r\n[SBSFU] state=CHECK_STATUS_ON_RESET");
  SFU_BOOT_ManageResetSources();

  /* Drop to unprivileged Thread mode using PSP before inspecting images or handling UART */
  SFU_MPU_EnterUnprivilegedMode();
  SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
}

static void SFU_BOOT_SM_CheckNewFwToDownload(void)
{
  SFU_ErrorStatus e_ret_status = SFU_ERROR;

  if (initialDeviceStatusCheck == 1U)
  {
    /* If a pending installation already committed to a retained candidate, resume it first
       so holding the button cannot accidentally destroy the only recovery candidate. */
    if (sbsfu_update_retained())
    {
      TRACE("\r\n[SBSFU] pending installation detected (floor=%u) -> checking retained candidate before UART download",
            (unsigned)sbsfu_versions.minimum_version);
      e_ret_status = SFU_ERROR;
    }
    else if (0U != BUTTON_PUSHED())
    {
      TRACE("\r\n[SBSFU] recovery: User button held -> entering UART/Ymodem update mode");
      m_UserRequestedDownload = 1U;
      e_ret_status = SFU_SUCCESS;
    }
  }
  else
  {
    TRACE("\r\n[SBSFU] recovery: no launchable active image -> entering UART/Ymodem recovery (floor=%u)",
          (unsigned)sbsfu_versions.minimum_version);
    e_ret_status = SFU_SUCCESS;
  }

  SFU_SET_SM_IF_CURR_STATE(e_ret_status, SFU_STATE_DOWNLOAD_NEW_USER_FW, SFU_STATE_VERIFY_USER_FW_STATUS);
}

static void SFU_BOOT_SM_CheckUserFwStatus(void)
{
  SFU_IMG_ImgInstallStateTypeDef e_PendingInstallStatus;

  if (initialDeviceStatusCheck == 1U)
  {
    TRACE("\r\n[SBSFU] state=CHECK_USER_FW_STATUS");
  }

  e_PendingInstallStatus = SFU_IMG_CheckPendingInstallation(&m_DwlSlotToInstall,
                                                            &m_ActiveSlotToResume,
                                                            &m_ActiveSlotToRollback);

  switch (e_PendingInstallStatus)
  {
    case SFU_IMG_FWUPDATE_STOPPED:
      TRACE("\r\n[SBSFU] install: interrupted update detected -> resuming SLOT_ACTIVE_%lu from SLOT_DWL_%lu",
            (unsigned long)m_ActiveSlotToResume, (unsigned long)(m_DwlSlotToInstall - SLOT_DWL_1 + 1U));
      SFU_SET_SM_CURR_STATE(SFU_STATE_RESUME_INSTALL_NEW_USER_FW);
      break;

    case SFU_IMG_FWIMAGE_TO_INSTALL:
      TRACE("\r\n[SBSFU] install: complete candidate detected in SLOT_DWL_%lu",
            (unsigned long)(m_DwlSlotToInstall - SLOT_DWL_1 + 1U));
      SFU_SET_SM_CURR_STATE(SFU_STATE_INSTALL_NEW_USER_FW);
      break;

    case SFU_IMG_NO_FWUPDATE:
      /* If floor is still pending (incomplete install) but no valid retained candidate exists,
         clear retained protection while KEEPING the durable floor so UART recovery requires >= floor. */
      if (sbsfu_update_retained())
      {
        TRACE("\r\n[SBSFU] recovery: pending install has missing/corrupt candidate; keeping floor=%u and entering UART recovery",
              (unsigned)sbsfu_versions.minimum_version);
        sbsfu_update_candidate_bad();
        initialDeviceStatusCheck = 0U;
        SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
        break;
      }

      m_ActiveSlotToExecute = 0U;
      if (SFU_IMG_DetectFW(MASTER_SLOT) == SFU_SUCCESS)
      {
        m_ActiveSlotToExecute = MASTER_SLOT;
        TRACE("\r\n[SBSFU] verify: active firmware detected in SLOT_ACTIVE_1");
        SFU_SET_SM_CURR_STATE(SFU_STATE_VERIFY_USER_FW_SIGNATURE);
      }
      else
      {
        if (initialDeviceStatusCheck == 1U)
        {
          TRACE("\r\n[SBSFU] recovery: no valid active firmware found -> waiting for UART/Ymodem upload");
          initialDeviceStatusCheck = 0U;
        }
        SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
      }
      break;

    default:
      SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
      break;
  }
}

static void SFU_BOOT_SM_DownloadNewUserFw(void)
{
  SFU_ErrorStatus          e_ret_status;
  SFU_LOADER_StatusTypeDef e_ret_status_app = SFU_LOADER_ERR_COM;
  uint32_t                 dwl_slot = SLOT_DWL_1;
  uint32_t                 u_size = 0U;

  TRACE("\r\n[SBSFU] receive: ready for Ymodem 1K upload (115200 8N1); 'i'=inspect, 'm'=MPU fault test, 'a'=abort, reset=escape\r\n");

  e_ret_status = SFU_LOADER_DownloadNewUserFw(&e_ret_status_app, &dwl_slot, &u_size);
  if (e_ret_status == SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] receive: complete (%lu bytes) -> rebooting to authenticate & install",
          (unsigned long)u_size);
    retry_counter_reset();
    SFU_SET_SM_CURR_STATE(SFU_STATE_REBOOT_STATE_MACHINE);
    return;
  }

  /* Report the exact failure reason clearly without erasing any valid active image */
  switch (e_ret_status_app)
  {
    case SFU_LOADER_ERR_FW_VERSION:
      TRACE("\r\n[SBSFU] version reject: candidate version below durable floor (%u) or active image",
            (unsigned)sbsfu_versions.minimum_version);
      SFU_EXCPT_SetError(SFU_EXCPT_VERSION_ERR);
      break;
    case SFU_LOADER_ERR_AUTH_FAILED:
      TRACE("\r\n[SBSFU] authenticate: candidate header signature/format rejected");
      SFU_EXCPT_SetError(SFU_EXCPT_HEADER_AUTH_ERR);
      break;
    case SFU_LOADER_ERR_FW_LENGTH:
      TRACE("\r\n[SBSFU] receive: image size exceeds slot bounds or mismatches header");
      SFU_EXCPT_SetError(SFU_EXCPT_FW_TOO_BIG);
      break;
    case SFU_LOADER_ERR_FLASH:
      TRACE("\r\n[SBSFU] receive: external QSPI staging error");
      SFU_EXCPT_SetError(SFU_EXCPT_FLASH_ERR);
      break;
    default:
      TRACE("\r\n[SBSFU] receive: transfer aborted or incomplete (active image and floor=%u unchanged)",
            (unsigned)sbsfu_versions.minimum_version);
      SFU_EXCPT_SetError(SFU_EXCPT_COM_ERR);
      break;
  }

  /* Never erase a valid retained recovery candidate! Allow user to retry reception or reset to boot active image. */
  if (m_UserRequestedDownload != 0U)
  {
    TRACE("\r\n[SBSFU] recovery: active image untouched; retry Ymodem upload or reset board to boot verified app");
  }
  SFU_SET_SM_CURR_STATE(SFU_STATE_DOWNLOAD_NEW_USER_FW);
}

static void SFU_BOOT_SM_InstallNewUserFw(void)
{
  SFU_ErrorStatus e_ret_status = SFU_ERROR;

  TRACE("\r\n[SBSFU] state=INSTALL_NEW_USER_FW");

  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_RUNTIME_PROTECT);
  FLOW_CONTROL_INIT(uFlowProtectValue, FLOW_CTRL_INIT_VALUE);
  e_ret_status = SFU_LL_SECU_CheckApplyStaticProtections();
  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_STATIC_PROTECT);
  if (e_ret_status == SFU_SUCCESS)
  {
    e_ret_status = SFU_LL_SECU_CheckApplyRuntimeProtections(SFU_SECOND_CONFIGURATION);
  }
  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_RUNTIME_PROTECT);
  if (e_ret_status != SFU_SUCCESS)
  {
    SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
    return;
  }

  /* Double-check version against durable floor + active image before installing */
  e_ret_status = SFU_IMG_CheckCandidateVersion(m_DwlSlotToInstall);
  if (e_ret_status == SFU_SUCCESS)
  {
    e_ret_status = SFU_IMG_CheckCandidateVersion(m_DwlSlotToInstall);
  }

  if (e_ret_status == SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] authenticate & install: verifying complete candidate, committing floor, writing active slot...");
    e_ret_status = SFU_IMG_TriggerImageInstallation(m_DwlSlotToInstall);
  }

  if (e_ret_status == SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] install: complete & verified (floor=%u) -> rebooting to launch",
          (unsigned)sbsfu_versions.minimum_version);
    retry_counter_reset();
    SFU_BOOT_ForceReboot();
  }
  else
  {
    TRACE("\r\n[SBSFU] install: rejected/failed (err=%u, floor=%u, pending=%u)",
          (unsigned)sbsfu_update_error(),
          (unsigned)sbsfu_versions.minimum_version,
          sbsfu_versions.pending ? 1U : 0U);
    SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
  }
}

static void SFU_BOOT_SM_ResumeInstallNewUserFw(void)
{
  SFU_ErrorStatus e_ret_status;

  TRACE("\r\n[SBSFU] state=RESUME_INSTALL_NEW_USER_FW");
  e_ret_status = SFU_IMG_TriggerResumeInstallation(m_ActiveSlotToResume, m_DwlSlotToInstall);

  if (e_ret_status == SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] install: resume complete & verified (floor=%u) -> rebooting to launch",
          (unsigned)sbsfu_versions.minimum_version);
    retry_counter_reset();
    SFU_BOOT_ForceReboot();
  }
  else if (!sbsfu_update_retained() && !sbsfu_update_faulted())
  {
    /* Candidate was missing/corrupt while durable floor remains intact -> enter UART recovery directly */
    TRACE("\r\n[SBSFU] recovery: retained candidate invalid; floor=%u preserved -> entering UART recovery",
          (unsigned)sbsfu_versions.minimum_version);
    initialDeviceStatusCheck = 0U;
    SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
  }
  else
  {
    SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
  }
}

static void SFU_BOOT_SM_RollbackInstallPrevUserFw(void)
{
  TRACE("\r\n[SBSFU] rollback is intentionally disabled (no-swap design)");
  SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
}

static void SFU_BOOT_SM_VerifyUserFwSignature(void)
{
  SFU_ErrorStatus e_ret_status = SFU_ERROR;

  TRACE("\r\n[SBSFU] verify: authenticating active application in SLOT_ACTIVE_1");

  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_RUNTIME_PROTECT);
  FLOW_CONTROL_INIT(uFlowProtectValue, FLOW_CTRL_INIT_VALUE);
  e_ret_status = SFU_LL_SECU_CheckApplyStaticProtections();
  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_STATIC_PROTECT);
  if (e_ret_status == SFU_SUCCESS)
  {
    e_ret_status = SFU_LL_SECU_CheckApplyRuntimeProtections(SFU_THIRD_CONFIGURATION);
  }
  FLOW_CONTROL_CHECK(uFlowProtectValue, FLOW_CTRL_RUNTIME_PROTECT);
  if (e_ret_status != SFU_SUCCESS)
  {
    SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
    return;
  }

  if (SFU_IMG_DetectFW(SLOT_ACTIVE_1) == SFU_SUCCESS)
  {
    FLOW_CONTROL_INIT(uFlowCryptoValue, FLOW_CTRL_INIT_VALUE);

    e_ret_status = SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1);
    if (e_ret_status == SFU_SUCCESS)
    {
      e_ret_status = SFU_IMG_VerifyActiveImg(SLOT_ACTIVE_1);
      if (e_ret_status == SFU_SUCCESS)
      {
        e_ret_status = SFU_IMG_VerifyActiveSlot(SLOT_ACTIVE_1);
        if (e_ret_status != SFU_SUCCESS)
        {
          TRACE("\r\n[SBSFU] verify: unexpected non-erased bytes past active payload");
        }
      }
      else
      {
        TRACE("\r\n[SBSFU] verify: active payload SHA-256 or vector check failed");
      }
    }
    else
    {
      TRACE("\r\n[SBSFU] verify: active header signature or version floor (%u) check failed",
            (unsigned)sbsfu_versions.minimum_version);
    }

    if (e_ret_status == SFU_SUCCESS)
    {
      FLOW_CONTROL_CHECK(uFlowCryptoValue, FLOW_CTRL_INTEGRITY);
    }
    else
    {
      TRACE("\r\n[SBSFU] recovery: active image unacceptable -> entering UART recovery (floor=%u)",
            (unsigned)sbsfu_versions.minimum_version);
      initialDeviceStatusCheck = 0U;
      SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
      return;
    }
  }
  else
  {
    initialDeviceStatusCheck = 0U;
    SFU_SET_SM_CURR_STATE(SFU_STATE_CHECK_NEW_FW_TO_DOWNLOAD);
    return;
  }

  SFU_SET_SM_IF_CURR_STATE(e_ret_status, SFU_STATE_EXECUTE_USER_FW, SFU_STATE_HANDLE_CRITICAL_FAILURE);
}

static void SFU_BOOT_SM_ExecuteUserFw(void)
{
  SFU_ErrorStatus e_ret_status;
  SE_StatusTypeDef e_se_status = SE_KO;

  TRACE("\r\n[SBSFU] launch: double-checking SLOT_ACTIVE_1 (v%u, %lu B) -> VTOR=0x%08lx",
        (unsigned)fw_image_header_validated.FwVersion,
        (unsigned long)fw_image_header_validated.FwSize,
        (unsigned long)(SlotStartAdd[SLOT_ACTIVE_1] + SFU_IMG_IMAGE_OFFSET));

  FLOW_CONTROL_CHECK(uFlowCryptoValue, FLOW_CTRL_INTEGRITY);

  FLOW_CONTROL_INIT(uFlowCryptoValue, FLOW_CTRL_INIT_VALUE);
  if (SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1) != SFU_SUCCESS)
  {
    SFU_EXCPT_Security_Error();
  }
  if (SFU_IMG_ControlActiveImgTag(SLOT_ACTIVE_1) != SFU_SUCCESS)
  {
    SFU_EXCPT_Security_Error();
  }
  if (SFU_IMG_VerifyActiveSlot(SLOT_ACTIVE_1) != SFU_SUCCESS)
  {
    SFU_EXCPT_Security_Error();
  }
  FLOW_CONTROL_CHECK(uFlowCryptoValue, FLOW_CTRL_INTEGRITY);

  e_ret_status = SFU_LL_FLASH_Config_Exe(m_ActiveSlotToExecute);
  if (e_ret_status != SFU_SUCCESS)
  {
    SFU_EXCPT_SetError(SFU_EXCPT_FLASH_CFG_ERR);
    SFU_BOOT_ForceReboot();
  }

  if ((SE_LockRestrictServices(&e_se_status) == SE_SUCCESS) &&
      (SE_LockRestrictServices(&e_se_status) == SE_SUCCESS))
  {
    retry_counter_reset();
    (void)SFU_BOOT_DeInit();
    TRACE("\r\n[SBSFU] launch: handing off to trusted SY-RTOS player (privileged Thread/MSP)\r\n");
    FLOW_CONTROL_STEP(uFlowCryptoValue, FLOW_STEP_LOCK_SERVICE, FLOW_CTRL_LOCK_SERVICE);
    (void)SFU_IMG_LaunchActiveImg(m_ActiveSlotToExecute);
  }
  else
  {
    SFU_EXCPT_SetError(SFU_EXCPT_LOCK_SE_SERVICES_ERR);
  }

  SFU_SET_SM_CURR_STATE(SFU_STATE_HANDLE_CRITICAL_FAILURE);
}

static void SFU_BOOT_SM_HandleCriticalFailure(void)
{
  uint32_t failures = retry_counter_increment();
  TRACE("\r\n[SBSFU] critical failure #%lu/%lu (update_err=%u)",
        (unsigned long)failures, (unsigned long)SBSFU_MAX_BOOT_RETRIES,
        (unsigned)sbsfu_update_error());

  if (sbsfu_update_faulted() || (failures >= SBSFU_MAX_BOOT_RETRIES))
  {
    enter_fatal_recovery_halt("repeated flash/metadata failure or corrupt version floor");
  }
  SFU_SET_SM_CURR_STATE(SFU_STATE_REBOOT_STATE_MACHINE);
}

static void SFU_BOOT_SM_RebootStateMachine(void)
{
  (void)SFU_BOOT_DeInit();
  SFU_BOOT_ForceReboot();
}

static SFU_ErrorStatus SFU_BOOT_CheckApplySecurityProtections(void)
{
  if (SFU_LL_SECU_CheckApplyStaticProtections() == SFU_SUCCESS)
  {
    return SFU_LL_SECU_CheckApplyRuntimeProtections(SFU_INITIAL_CONFIGURATION);
  }
  return SFU_ERROR;
}

static SFU_ErrorStatus SFU_BOOT_SystemSecurity_Config(void)
{
  (void)SFU_COM_Init();
  if (SFU_BOOT_CheckApplySecurityProtections() != SFU_SUCCESS)
  {
    TRACE("\r\n[SBSFU] ERROR: security check failed");
    return SFU_ERROR;
  }
  return SFU_SUCCESS;
}

static SFU_ErrorStatus SFU_BOOT_SecuritySafetyCheck(void)
{
  return SFU_LL_SECU_IWDG_Refresh();
}

static void SFU_BOOT_ManageResetSources(void)
{
  SFU_RESET_IdTypeDef reset_src = SFU_RESET_UNKNOWN;
  SFU_LL_SECU_GetResetSources(&reset_src);
  TRACE("\r\n[SBSFU] reset_src=%u", (unsigned)reset_src);
  SFU_LL_SECU_ClearResetSources();
}
