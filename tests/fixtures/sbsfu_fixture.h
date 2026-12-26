#ifndef SBSFU_FIXTURE_H
#define SBSFU_FIXTURE_H

#include "sbsfu_update.h"

typedef struct {
    uint8_t metadata[3U * 4096U];
    uint8_t *download;
    unsigned erases;
    unsigned writes;
    bool fail_read;
    bool fail_write;
} SbsfuTestFlash;

void sbsfu_test_flash_init(SbsfuTestFlash *flash, uint8_t *download);
SbsfuVersionIo sbsfu_test_io(SbsfuTestFlash *flash);
SE_FwRawHeaderTypeDef sbsfu_test_header(uint16_t version, uint32_t bytes);

#endif
