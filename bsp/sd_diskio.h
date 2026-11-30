#ifndef SD_DISKIO_H
#define SD_DISKIO_H

#include <stdbool.h>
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
void sd_diskio_tx_dma_irq(void);
void sd_diskio_sd_irq(void);
bool sd_diskio_media_info(uint32_t *block_count, uint16_t *block_bytes);
bool sd_diskio_read_blocks(uint32_t lba, uint32_t count, uint8_t *dst);
bool sd_diskio_write_blocks(uint32_t lba, uint32_t count, const uint8_t *src);
void sd_diskio_get_diagnostics(SdDiskDiagnostics *out);

#endif
