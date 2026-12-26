#include "sbsfu_version.h"
#include <string.h>

typedef struct {
    uint32_t generation;
    uint16_t version;
    bool pending;
    bool valid;
    bool blank;
    bool obsolete;
} VersionRecord;

static const uint8_t commit_marker[8] = {'S', 'F', 'V', 'C', 'O', 'M', '1', 0};

static uint16_t read16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8U));
}

static uint32_t read32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8U) |
           ((uint32_t)data[2] << 16U) | ((uint32_t)data[3] << 24U);
}

static void write16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8U);
}

static void write32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8U);
    data[2] = (uint8_t)(value >> 16U);
    data[3] = (uint8_t)(value >> 24U);
}

static uint32_t record_crc(const uint8_t *data)
{
    static const uint32_t crc_nibble[16] = {
        UINT32_C(0x00000000), UINT32_C(0x1DB71064), UINT32_C(0x3B6E20C8), UINT32_C(0x26D930AC),
        UINT32_C(0x76DC4190), UINT32_C(0x6B6B51F4), UINT32_C(0x4DB26158), UINT32_C(0x5005713C),
        UINT32_C(0xEDB88320), UINT32_C(0xF00F9344), UINT32_C(0xD6D6A3E8), UINT32_C(0xCB61B38C),
        UINT32_C(0x9B64C2B0), UINT32_C(0x86D3D2D4), UINT32_C(0xA00AE278), UINT32_C(0xBDBDF21C)
    };
    uint32_t crc = UINT32_MAX;
    size_t i;
    for (i = 0U; i < 16U; ++i) {
        crc = (crc >> 4U) ^ crc_nibble[(crc ^ data[i]) & 15U];
        crc = (crc >> 4U) ^ crc_nibble[(crc ^ (data[i] >> 4U)) & 15U];
    }
    return ~crc;
}

static bool erased(const uint8_t *data, size_t bytes)
{
    size_t i;
    for (i = 0U; i < bytes; ++i) {
        if (data[i] != 0xFFU) {
            return false;
        }
    }
    return true;
}

static uint32_t slot_offset(unsigned slot)
{
    return SBSFU_VERSION_QSPI_OFFSET + slot * SBSFU_VERSION_SECTOR_BYTES;
}

static VersionRecord decode(const uint8_t data[SBSFU_VERSION_RECORD_BYTES])
{
    VersionRecord record = {0};
    uint32_t crc = record_crc(data);
    record.generation = read32(data + 4U);
    record.version = read16(data + 8U);
    record.pending = read16(data + 10U) == 1U;
    record.blank = erased(data, SBSFU_VERSION_RECORD_BYTES);
    record.obsolete = !erased(data + 32U, 8U);
    record.valid = memcmp(data, "SFV1", 4U) == 0 &&
                   record.version != 0U &&
                   read16(data + 10U) <= 1U &&
                   read32(data + 12U) == ~record.generation &&
                   read32(data + 16U) == crc &&
                   read32(data + 20U) == ~crc &&
                   memcmp(data + 24U, commit_marker, sizeof commit_marker) == 0;
    return record;
}

SbsfuVersionResult sbsfu_version_open(SbsfuVersionStore *store, const SbsfuVersionIo *io)
{
    SbsfuVersionIo channels;
    uint8_t data[2][SBSFU_VERSION_RECORD_BYTES];
    VersionRecord record[2];
    unsigned i;
    int selected = -1;
    if (store == NULL) {
        return SBSFU_VERSION_INVALID;
    }
    store->ready = false;
    if (io == NULL || io->read == NULL || io->erase == NULL || io->write == NULL) {
        return SBSFU_VERSION_INVALID;
    }
    channels = *io;
    memset(store, 0, sizeof *store);
    store->io = channels;
    for (i = 0U; i < 2U; ++i) {
        if (!channels.read(channels.context, slot_offset(i), data[i], sizeof data[i])) {
            return SBSFU_VERSION_IO_ERROR;
        }
        record[i] = decode(data[i]);
        if (record[i].valid && !record[i].obsolete) {
            selected = (int)i;
        }
    }
    if (selected < 0) {
        return record[0].blank && record[1].blank ? SBSFU_VERSION_UNPROVISIONED : SBSFU_VERSION_CORRUPT;
    }
    if (record[0].valid && !record[0].obsolete && record[1].valid && !record[1].obsolete) {
        if (record[0].generation == record[1].generation) {
            if (memcmp(data[0], data[1], sizeof data[0]) != 0) {
                return SBSFU_VERSION_CORRUPT;
            }
            selected = 0;
        } else if (record[0].generation == record[1].generation + 1U) {
            selected = 0;
        } else if (record[1].generation == record[0].generation + 1U) {
            selected = 1;
        } else {
            return SBSFU_VERSION_CORRUPT;
        }
    }
    for (i = 0U; i < 2U; ++i) {
        if (record[i].valid && record[i].version > record[selected].version) {
            return SBSFU_VERSION_CORRUPT;
        }
    }
    store->generation = record[selected].generation;
    store->minimum_version = record[selected].version;
    store->pending = record[selected].pending;
    store->active_slot = (uint8_t)selected;
    store->ready = true;
    return SBSFU_VERSION_OK;
}

SbsfuVersionResult sbsfu_version_check(const SbsfuVersionStore *store, uint16_t version)
{
    if (store == NULL || !store->ready) {
        return SBSFU_VERSION_INVALID;
    }
    return version < store->minimum_version ? SBSFU_VERSION_ROLLBACK : SBSFU_VERSION_OK;
}

static SbsfuVersionResult retire_slot(SbsfuVersionStore *store, unsigned slot)
{
    const uint8_t obsolete[8] = {0};
    uint8_t verify[8];
    uint32_t offset = slot_offset(slot) + 32U;
    SbsfuVersionIo *io = &store->io;
    if (!io->write(io->context, offset, obsolete, sizeof obsolete) ||
        !io->read(io->context, offset, verify, sizeof verify) ||
        memcmp(verify, obsolete, sizeof obsolete) != 0) {
        store->ready = false;
        return SBSFU_VERSION_IO_ERROR;
    }
    return SBSFU_VERSION_OK;
}

static SbsfuVersionResult commit(SbsfuVersionStore *store, uint16_t version, bool pending)
{
    uint8_t data[SBSFU_VERSION_RECORD_BYTES];
    uint8_t verify[SBSFU_VERSION_RECORD_BYTES];
    uint32_t generation = store->generation + 1U;
    unsigned target = 1U - store->active_slot;
    uint32_t offset = slot_offset(target);
    uint32_t crc;
    SbsfuVersionIo *io = &store->io;
    memset(data, 0xFF, sizeof data);
    memcpy(data, "SFV1", 4U);
    write32(data + 4U, generation);
    write16(data + 8U, version);
    write16(data + 10U, pending ? 1U : 0U);
    write32(data + 12U, ~generation);
    crc = record_crc(data);
    write32(data + 16U, crc);
    write32(data + 20U, ~crc);
    memcpy(data + 24U, commit_marker, sizeof commit_marker);

    if (!io->erase(io->context, offset) ||
        !io->write(io->context, offset, data, 24U) ||
        !io->write(io->context, offset + 24U, data + 24U, sizeof commit_marker) ||
        !io->read(io->context, offset, verify, sizeof verify) ||
        memcmp(data, verify, sizeof data) != 0) {
        store->ready = false;
        return SBSFU_VERSION_IO_ERROR;
    }

    /* A corrupt newest record must not resurrect a previously accepted lower floor. */
    if (retire_slot(store, store->active_slot) != SBSFU_VERSION_OK) {
        return SBSFU_VERSION_IO_ERROR;
    }
    store->generation = generation;
    store->minimum_version = version;
    store->pending = pending;
    store->active_slot = (uint8_t)target;
    return SBSFU_VERSION_OK;
}

SbsfuVersionResult sbsfu_version_accept(SbsfuVersionStore *store, uint16_t authenticated_version)
{
    SbsfuVersionResult result = sbsfu_version_check(store, authenticated_version);
    if (result != SBSFU_VERSION_OK) {
        return result;
    }
    if (store->pending && authenticated_version == store->minimum_version) {
        const uint8_t obsolete[8] = {0};
        uint8_t marker[8];
        unsigned previous = 1U - store->active_slot;
        if (!store->io.read(store->io.context, slot_offset(previous) + 32U, marker, sizeof marker)) {
            store->ready = false;
            return SBSFU_VERSION_IO_ERROR;
        }
        return memcmp(marker, obsolete, sizeof marker) == 0 ? SBSFU_VERSION_OK : retire_slot(store, previous);
    }
    return commit(store, authenticated_version, true);
}

SbsfuVersionResult sbsfu_version_complete(SbsfuVersionStore *store)
{
    if (store == NULL || !store->ready) {
        return SBSFU_VERSION_INVALID;
    }
    return store->pending ? commit(store, store->minimum_version, false) : SBSFU_VERSION_OK;
}
