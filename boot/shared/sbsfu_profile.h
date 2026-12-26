#ifndef SBSFU_PROFILE_H
#define SBSFU_PROFILE_H

/* Preinclude the project configuration before pinned, same-directory ST headers. */
#include "config/se_crypto_config.h"
#include "config/app_sfu.h"

#if defined(SFU_WRP_PROTECT_ENABLE) || defined(SFU_RDP_PROTECT_ENABLE) || \
    defined(SFU_PCROP_PROTECT_ENABLE) || defined(SFU_DAP_PROTECT_ENABLE) || \
    defined(SFU_IWDG_PROTECT_ENABLE) || defined(SECBOOT_OB_DEV_MODE) || \
    defined(SFU_FINAL_SECURE_LOCK_ENABLE) || defined(ENABLE_IMAGE_STATE_HANDLING)
#error "SBSFU learning profile forbids automatic protections, watchdog and rollback"
#endif

#endif
