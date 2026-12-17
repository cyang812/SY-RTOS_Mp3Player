#ifndef SBSFU_QSPI_H
#define SBSFU_QSPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sbsfu_layout.h"
#include "sbsfu_receipt.h"
#include "sbsfu_version.h"

bool sbsfu_qspi_init(void);
void sbsfu_qspi_deinit(void);

bool sbsfu_qspi_download_read(uint32_t offset, uint8_t *data, size_t bytes);
bool sbsfu_qspi_download_write(uint32_t offset, const uint8_t *data, size_t bytes);
bool sbsfu_qspi_download_erase(uint32_t offset, uint32_t bytes);
bool sbsfu_qspi_download_compare(uint32_t offset, uint32_t pattern1, uint32_t pattern2, uint32_t bytes);

const SbsfuVersionIo *sbsfu_qspi_meta_io(void);

#endif
