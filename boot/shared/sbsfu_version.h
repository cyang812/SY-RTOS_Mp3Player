#ifndef SBSFU_VERSION_H
#define SBSFU_VERSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SBSFU_VERSION_QSPI_OFFSET UINT32_C(0x009FE000)
#define SBSFU_VERSION_SECTOR_BYTES 4096U
#define SBSFU_VERSION_RECORD_BYTES 40U

typedef enum {
    SBSFU_VERSION_OK,
    SBSFU_VERSION_UNPROVISIONED,
    SBSFU_VERSION_CORRUPT,
    SBSFU_VERSION_IO_ERROR,
    SBSFU_VERSION_ROLLBACK,
    SBSFU_VERSION_INVALID
} SbsfuVersionResult;

typedef struct {
    void *context;
    bool (*read)(void *context, uint32_t offset, uint8_t *data, size_t bytes);
    bool (*erase)(void *context, uint32_t offset);
    bool (*write)(void *context, uint32_t offset, const uint8_t *data, size_t bytes);
} SbsfuVersionIo;

typedef struct {
    SbsfuVersionIo io;
    uint32_t generation;
    uint16_t minimum_version;
    uint8_t active_slot;
    bool pending;
    bool ready;
} SbsfuVersionStore;

SbsfuVersionResult sbsfu_version_open(SbsfuVersionStore *store, const SbsfuVersionIo *io);
SbsfuVersionResult sbsfu_version_check(const SbsfuVersionStore *store, uint16_t version);
/* Call only after native SBSFU has authenticated the complete candidate. */
SbsfuVersionResult sbsfu_version_accept(SbsfuVersionStore *store, uint16_t authenticated_version);
/* Call only after native SBSFU has verified the installed image. */
SbsfuVersionResult sbsfu_version_complete(SbsfuVersionStore *store);

#endif
