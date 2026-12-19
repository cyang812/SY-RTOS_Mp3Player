#ifndef SBSFU_UPDATE_H
#define SBSFU_UPDATE_H

#include "sbsfu_profile.h"
#include "se_def_metadata.h"
#include "sfu_def.h"
#include "sbsfu_layout.h"
#include "sbsfu_receipt.h"

typedef enum {
    SBSFU_UPDATE_NONE,
    SBSFU_UPDATE_HEADER,
    SBSFU_UPDATE_VERSION,
    SBSFU_UPDATE_VECTOR,
    SBSFU_UPDATE_FLOOR,
    SBSFU_UPDATE_RECEIVE,
    SBSFU_UPDATE_RETAINED,
    SBSFU_UPDATE_STORAGE
} SbsfuUpdateError;

extern SbsfuVersionStore sbsfu_versions;

SFU_ErrorStatus sbsfu_update_init(const SbsfuVersionIo *io);
SFU_ErrorStatus sbsfu_update_header(const SE_FwRawHeaderTypeDef *header);
SFU_ErrorStatus sbsfu_update_check_version(uint16_t current, uint16_t candidate);
SFU_ErrorStatus sbsfu_update_vectors(const SE_FwRawHeaderTypeDef *header, uint32_t sp, uint32_t pc);
SFU_ErrorStatus sbsfu_update_accept(const SE_FwRawHeaderTypeDef *authenticated_header);
SFU_ErrorStatus sbsfu_update_complete(void);
SFU_ErrorStatus sbsfu_update_receipt_matches(const SE_FwRawHeaderTypeDef *header);
SFU_ErrorStatus sbsfu_update_begin_receive(const SE_FwRawHeaderTypeDef *authenticated_header, uint32_t bytes);
SFU_ErrorStatus sbsfu_update_receive_bytes(uint32_t bytes);
SFU_ErrorStatus sbsfu_update_end_receive(void);
SFU_ErrorStatus sbsfu_update_clear_receipt(void);
void sbsfu_update_abort_receive(void);
void sbsfu_update_candidate_bad(void);
void sbsfu_update_io_failed(void);
bool sbsfu_update_faulted(void);
bool sbsfu_update_retained(void);
SbsfuUpdateError sbsfu_update_error(void);

#endif
