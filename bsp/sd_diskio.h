#ifndef SD_DISKIO_H
#define SD_DISKIO_H

#include <stdint.h>

typedef struct {
    uint32_t stage;
    uint32_t hal_error;
    uint32_t os_error;
    uint32_t abort_status;
    uint32_t unexpected_callbacks;
    uint32_t resets;
} SdDiskDiagnostics;

void sd_diskio_reset(void);
void sd_diskio_dma_irq(void);
void sd_diskio_sd_irq(void);
void sd_diskio_get_diagnostics(SdDiskDiagnostics *out);

#endif
