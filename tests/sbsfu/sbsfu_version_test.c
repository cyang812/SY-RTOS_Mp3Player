#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sbsfu_version.h"

typedef struct {
    uint8_t bytes[8192];
    unsigned mutations;
    unsigned reads;
    unsigned fail_mutation;
    unsigned fail_read;
    unsigned skip_write;
    size_t partial_bytes;
} Flash;

static Flash flash;
static Flash saved;

static size_t flash_index(uint32_t offset, size_t bytes)
{
    assert(offset >= UINT32_C(0x009FE000));
    assert(offset < UINT32_C(0x00A00000));
    assert(bytes <= (size_t)(UINT32_C(0x00A00000) - offset));
    return (size_t)(offset - UINT32_C(0x009FE000));
}

static bool read_flash(void *context, uint32_t offset, uint8_t *data, size_t bytes)
{
    Flash *device = context;
    size_t index = flash_index(offset, bytes);
    ++device->reads;
    if (device->fail_read == device->reads) {
        return false;
    }
    memcpy(data, device->bytes + index, bytes);
    return true;
}

static bool erase_flash(void *context, uint32_t offset)
{
    Flash *device = context;
    size_t index = flash_index(offset, 4096U);
    bool fail = ++device->mutations == device->fail_mutation;
    size_t bytes = fail && device->partial_bytes < 4096U ? device->partial_bytes : 4096U;
    assert((offset & 4095U) == 0U);
    memset(device->bytes + index, 0xFF, bytes);
    return !fail;
}

static bool write_flash(void *context, uint32_t offset, const uint8_t *data, size_t bytes)
{
    Flash *device = context;
    size_t index = flash_index(offset, bytes);
    bool fail = ++device->mutations == device->fail_mutation;
    size_t count = fail && device->partial_bytes < bytes ? device->partial_bytes : bytes;
    size_t i;
    if (device->skip_write == device->mutations) {
        return true;
    }
    for (i = 0U; i < count; ++i) {
        assert((device->bytes[index + i] & data[i]) == data[i]);
        device->bytes[index + i] &= data[i];
    }
    return !fail;
}

static SbsfuVersionIo io(void)
{
    SbsfuVersionIo result = {&flash, read_flash, erase_flash, write_flash};
    return result;
}

static void put32(uint8_t *data, uint32_t value)
{
    unsigned i;
    for (i = 0U; i < 4U; ++i) {
        data[i] = (uint8_t)(value >> (8U * i));
    }
}

static uint32_t fixture_crc(const uint8_t *data, size_t bytes)
{
    uint32_t crc = UINT32_MAX;
    size_t i;
    unsigned bit;
    for (i = 0U; i < bytes; ++i) {
        crc ^= data[i];
        for (bit = 0U; bit < 8U; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? UINT32_C(0xEDB88320) : 0U);
        }
    }
    return ~crc;
}

static void seed_record(unsigned slot, uint32_t generation, uint16_t version, bool pending)
{
    uint8_t *record = flash.bytes + slot * 4096U;
    uint32_t crc;
    memset(record, 0xFF, 4096U);
    memcpy(record, "SFV1", 4U);
    put32(record + 4U, generation);
    record[8] = (uint8_t)version;
    record[9] = (uint8_t)(version >> 8U);
    record[10] = pending ? 1U : 0U;
    record[11] = 0U;
    put32(record + 12U, ~generation);
    crc = fixture_crc(record, 16U);
    put32(record + 16U, crc);
    put32(record + 20U, ~crc);
    memcpy(record + 24U, "SFVCOM1", 8U);
}

static void reset_flash(void)
{
    memset(&flash, 0, sizeof flash);
    memset(flash.bytes, 0xFF, sizeof flash.bytes);
}

static void check_policy_and_reboot(void)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    reset_flash();
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_UNPROVISIONED);
    assert(sbsfu_version_accept(&store, 1U) == SBSFU_VERSION_INVALID);
    assert(flash.mutations == 0U);
    flash.bytes[0] = 0U;
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);

    reset_flash();
    seed_record(0U, 1U, 7U, false);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == 7U && !store.pending);
    assert(sbsfu_version_check(&store, 6U) == SBSFU_VERSION_ROLLBACK);
    assert(sbsfu_version_accept(&store, 6U) == SBSFU_VERSION_ROLLBACK);
    assert(flash.mutations == 0U);
    assert(sbsfu_version_check(&store, 7U) == SBSFU_VERSION_OK);
    assert(sbsfu_version_check(&store, 8U) == SBSFU_VERSION_OK);

    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == 8U && store.pending);
    assert(sbsfu_version_check(&store, 7U) == SBSFU_VERSION_ROLLBACK);
    flash.mutations = 0U;
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    assert(flash.mutations == 0U);
    assert(sbsfu_version_complete(&store) == SBSFU_VERSION_OK);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == 8U && !store.pending);
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    assert(store.pending && store.minimum_version == 8U);
}

static void check_corruption_and_wrap(void)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    reset_flash();
    seed_record(0U, UINT32_MAX, 7U, false);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == 8U && store.generation == 0U);
    flash.bytes[4096U + 8U] ^= 1U;
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);
    assert(sbsfu_version_check(&store, 7U) == SBSFU_VERSION_INVALID);

    reset_flash();
    seed_record(0U, 4U, 7U, false);
    seed_record(1U, 4U, 8U, true);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);
    seed_record(1U, 5U, 6U, true);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);
    seed_record(1U, 9U, 8U, true);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);

    reset_flash();
    seed_record(0U, 1U, UINT16_MAX, false);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(sbsfu_version_accept(&store, 0U) == SBSFU_VERSION_ROLLBACK);
    assert(sbsfu_version_accept(&store, UINT16_MAX) == SBSFU_VERSION_OK);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == UINT16_MAX);
}

static void check_interrupted_retirement(void)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    reset_flash();
    seed_record(0U, 1U, 7U, false);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    flash.fail_mutation = 4U;
    flash.partial_bytes = 0U;
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_IO_ERROR);
    flash.fail_mutation = 0U;
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(store.minimum_version == 8U && store.pending);
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    flash.bytes[4096U + 8U] ^= 1U;
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_CORRUPT);
}

static unsigned check_power_cuts(bool completing)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    unsigned operation;
    unsigned count = 0U;
    size_t cut;
    reset_flash();
    seed_record(0U, 1U, 7U, false);
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
    assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_OK);
    if (!completing) {
        assert(sbsfu_version_complete(&store) == SBSFU_VERSION_OK);
    }
    saved = flash;
    for (operation = 1U; operation <= 4U; ++operation) {
        size_t length = operation == 1U ? 4096U : (operation == 2U ? 24U : 8U);
        for (cut = 0U; cut <= length; ++cut) {
            SbsfuVersionResult result;
            flash = saved;
            flash.fail_mutation = 0U;
            flash.fail_read = 0U;
            assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
            flash.mutations = 0U;
            flash.fail_mutation = operation;
            flash.partial_bytes = cut;
            result = completing ? sbsfu_version_complete(&store) : sbsfu_version_accept(&store, 9U);
            assert(result == SBSFU_VERSION_IO_ERROR);
            assert(sbsfu_version_check(&store, 9U) == SBSFU_VERSION_INVALID);
            flash.fail_mutation = 0U;
            assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
            if (completing) {
                assert(store.minimum_version == 8U);
            } else {
                bool new_committed = operation > 3U || (operation == 3U && cut == 8U);
                assert(store.minimum_version == (new_committed ? 9U : 8U));
                assert(sbsfu_version_check(&store, 7U) == SBSFU_VERSION_ROLLBACK);
                if (new_committed) {
                    assert(store.pending);
                    assert(sbsfu_version_check(&store, 8U) == SBSFU_VERSION_ROLLBACK);
                }
            }
            ++count;
        }
    }
    return count;
}

static void check_read_errors(void)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    unsigned read;
    reset_flash();
    seed_record(0U, 1U, 7U, false);
    flash.fail_read = 1U;
    assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_IO_ERROR);
    assert(sbsfu_version_check(&store, 8U) == SBSFU_VERSION_INVALID);
    for (read = 1U; read <= 2U; ++read) {
        reset_flash();
        seed_record(0U, 1U, 7U, false);
        assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
        flash.reads = 0U;
        flash.fail_read = read;
        assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_IO_ERROR);
        assert(sbsfu_version_check(&store, 8U) == SBSFU_VERSION_INVALID);
        flash.fail_read = 0U;
        assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
        assert(store.minimum_version == 8U && store.pending);
    }
}

static void check_unpersisted_writes(void)
{
    SbsfuVersionStore store;
    SbsfuVersionIo ops = io();
    unsigned mutation;
    for (mutation = 2U; mutation <= 4U; ++mutation) {
        reset_flash();
        seed_record(0U, 1U, 7U, false);
        assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
        flash.skip_write = mutation;
        assert(sbsfu_version_accept(&store, 8U) == SBSFU_VERSION_IO_ERROR);
        assert(sbsfu_version_check(&store, 8U) == SBSFU_VERSION_INVALID);
        flash.skip_write = 0U;
        assert(sbsfu_version_open(&store, &ops) == SBSFU_VERSION_OK);
        assert(store.minimum_version == (mutation == 4U ? 8U : 7U));
    }
}

int main(void)
{
    unsigned cuts;
    check_policy_and_reboot();
    check_corruption_and_wrap();
    check_interrupted_retirement();
    cuts = check_power_cuts(false) + check_power_cuts(true);
    check_read_errors();
    check_unpersisted_writes();
    printf("PASS: native uint16 version floor, explicit provisioning, corruption and %u power-cut boundaries\n", cuts);
    return 0;
}
