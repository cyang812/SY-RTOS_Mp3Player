#include "sbsfu_receipt.h"
#include <string.h>

static const uint8_t commit_marker[8] = {'S','F','R','C','P','T','1',0};

static bool valid_io(const SbsfuVersionIo *io)
{
    return io != NULL && io->read != NULL && io->write != NULL && io->erase != NULL;
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8U) |
           ((uint32_t)data[2] << 16U) | ((uint32_t)data[3] << 24U);
}

static void write32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8U);
    data[2] = (uint8_t)(value >> 16U);
    data[3] = (uint8_t)(value >> 24U);
}

static bool erased(const uint8_t *data)
{
    size_t i;
    for (i = 0U; i < SBSFU_RECEIPT_RECORD_BYTES; ++i) {
        if (data[i] != 0xFFU) { return false; }
    }
    return true;
}

SbsfuReceiptResult sbsfu_receipt_clear(const SbsfuVersionIo *io)
{
    uint8_t data[SBSFU_RECEIPT_RECORD_BYTES];
    if (!valid_io(io)) { return SBSFU_RECEIPT_INVALID; }
    if (!io->erase(io->context, SBSFU_RECEIPT_QSPI_OFFSET) ||
        !io->read(io->context, SBSFU_RECEIPT_QSPI_OFFSET, data, sizeof data) ||
        !erased(data)) {
        return SBSFU_RECEIPT_IO_ERROR;
    }
    return SBSFU_RECEIPT_OK;
}

SbsfuReceiptResult sbsfu_receipt_match(const SbsfuVersionIo *io,
                                     const uint8_t signature[64], uint32_t bytes)
{
    uint8_t data[SBSFU_RECEIPT_RECORD_BYTES];
    if (!valid_io(io) || signature == NULL || bytes == 0U) { return SBSFU_RECEIPT_INVALID; }
    if (!io->read(io->context, SBSFU_RECEIPT_QSPI_OFFSET, data, sizeof data)) {
        return SBSFU_RECEIPT_IO_ERROR;
    }
    if (memcmp(data + 72U, commit_marker, sizeof commit_marker) != 0) {
        return SBSFU_RECEIPT_MISSING;
    }
    if (read32(data + 64U) != bytes || read32(data + 68U) != ~bytes ||
        memcmp(data, signature, 64U) != 0) {
        return SBSFU_RECEIPT_MISMATCH;
    }
    return SBSFU_RECEIPT_OK;
}

SbsfuReceiptResult sbsfu_receipt_complete(const SbsfuVersionIo *io,
                                        const uint8_t signature[64], uint32_t bytes)
{
    uint8_t data[SBSFU_RECEIPT_RECORD_BYTES];
    uint8_t verify[SBSFU_RECEIPT_RECORD_BYTES];
    if (!valid_io(io) || signature == NULL || bytes == 0U) { return SBSFU_RECEIPT_INVALID; }
    if (!io->read(io->context, SBSFU_RECEIPT_QSPI_OFFSET, verify, sizeof verify)) {
        return SBSFU_RECEIPT_IO_ERROR;
    }
    if (!erased(verify)) { return SBSFU_RECEIPT_INVALID; }
    memcpy(data, signature, 64U);
    write32(data + 64U, bytes);
    write32(data + 68U, ~bytes);
    memcpy(data + 72U, commit_marker, sizeof commit_marker);
    if (!io->write(io->context, SBSFU_RECEIPT_QSPI_OFFSET, data, 72U) ||
        !io->write(io->context, SBSFU_RECEIPT_QSPI_OFFSET + 72U, data + 72U, 8U) ||
        !io->read(io->context, SBSFU_RECEIPT_QSPI_OFFSET, verify, sizeof verify) ||
        memcmp(data, verify, sizeof data) != 0) {
        return SBSFU_RECEIPT_IO_ERROR;
    }
    return SBSFU_RECEIPT_OK;
}
