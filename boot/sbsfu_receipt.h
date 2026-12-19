#ifndef SBSFU_RECEIPT_H
#define SBSFU_RECEIPT_H

#include "sbsfu_version.h"

#define SBSFU_RECEIPT_QSPI_OFFSET UINT32_C(0x009FD000)
#define SBSFU_RECEIPT_RECORD_BYTES 80U

typedef enum {
    SBSFU_RECEIPT_OK,
    SBSFU_RECEIPT_MISSING,
    SBSFU_RECEIPT_MISMATCH,
    SBSFU_RECEIPT_IO_ERROR,
    SBSFU_RECEIPT_INVALID
} SbsfuReceiptResult;

SbsfuReceiptResult sbsfu_receipt_clear(const SbsfuVersionIo *io);
SbsfuReceiptResult sbsfu_receipt_complete(const SbsfuVersionIo *io,
                                        const uint8_t signature[64], uint32_t bytes);
SbsfuReceiptResult sbsfu_receipt_match(const SbsfuVersionIo *io,
                                     const uint8_t signature[64], uint32_t bytes);

#endif
