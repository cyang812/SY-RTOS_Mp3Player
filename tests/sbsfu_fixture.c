#include "sbsfu_fixture.h"
#include <assert.h>
#include <string.h>

static uint8_t *resolve(SbsfuTestFlash *flash, uint32_t offset, size_t bytes)
{
    if (offset >= SBSFU_RECEIPT_QSPI_OFFSET &&
        offset < SBSFU_VERSION_QSPI_OFFSET + 2U * SBSFU_VERSION_SECTOR_BYTES &&
        bytes <= SBSFU_VERSION_QSPI_OFFSET + 2U * SBSFU_VERSION_SECTOR_BYTES - offset) {
        return flash->metadata + offset - SBSFU_RECEIPT_QSPI_OFFSET;
    }
    assert(offset >= SBSFU_DOWNLOAD_QSPI_OFFSET);
    assert(offset < SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES);
    assert(bytes <= SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES - offset);
    return flash->download + offset - SBSFU_DOWNLOAD_QSPI_OFFSET;
}

static bool read_bytes(void *context, uint32_t offset, uint8_t *data, size_t bytes)
{
    SbsfuTestFlash *flash = context;
    if (flash->fail_read) { return false; }
    memcpy(data, resolve(flash, offset, bytes), bytes);
    return true;
}

static bool erase_sector(void *context, uint32_t offset)
{
    SbsfuTestFlash *flash = context;
    assert((offset & 4095U) == 0U);
    ++flash->erases;
    if (flash->fail_write) { return false; }
    memset(resolve(flash, offset, 4096U), 0xFF, 4096U);
    return true;
}

static bool write_bytes(void *context, uint32_t offset, const uint8_t *data, size_t bytes)
{
    SbsfuTestFlash *flash = context;
    uint8_t *destination = resolve(flash, offset, bytes);
    size_t i;
    ++flash->writes;
    if (flash->fail_write) { return false; }
    for (i = 0U; i < bytes; ++i) {
        assert((destination[i] & data[i]) == data[i]);
        destination[i] &= data[i];
    }
    return true;
}

void sbsfu_test_flash_init(SbsfuTestFlash *flash, uint8_t *download)
{
    static const uint8_t initial_floor[40] = {
        0x53,0x46,0x56,0x31,0x01,0x00,0x00,0x00,0x07,0x00,0x00,0x00,0xFE,0xFF,0xFF,0xFF,
        0x3D,0x2E,0x6A,0x17,0xC2,0xD1,0x95,0xE8,0x53,0x46,0x56,0x43,0x4F,0x4D,0x31,0x00,
        0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
    };
    memset(flash, 0, sizeof *flash);
    flash->download = download;
    memset(flash->metadata, 0xFF, sizeof flash->metadata);
    memcpy(flash->metadata + 4096U, initial_floor, sizeof initial_floor);
    memset(download, 0xFF, SBSFU_DOWNLOAD_BYTES);
}

SbsfuVersionIo sbsfu_test_io(SbsfuTestFlash *flash)
{
    SbsfuVersionIo result = {flash, read_bytes, erase_sector, write_bytes};
    return result;
}

SE_FwRawHeaderTypeDef sbsfu_test_header(uint16_t version, uint32_t bytes)
{
    SE_FwRawHeaderTypeDef header;
    memset(&header, 0, sizeof header);
    memcpy(header.SFUMagic, "SFU1", 4U);
    header.ProtocolVersion = 1U;
    header.FwVersion = version;
    header.FwSize = bytes;
    header.PartialFwSize = bytes;
    memset(header.FwTag, 0x5A, sizeof header.FwTag);
    memcpy(header.PartialFwTag, header.FwTag, sizeof header.FwTag);
    memset(header.HeaderSignature, 0x11, sizeof header.HeaderSignature);
    return header;
}
