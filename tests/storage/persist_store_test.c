#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "display.h"
#include "persist_store.h"

_Static_assert(sizeof(PersistRecord) == 2048U, "PersistRecord must be exactly 2048 bytes");
_Static_assert(sizeof(PersistRecord) == PERSIST_RECORD_BYTES, "PersistRecord size constant mismatch");
_Static_assert(offsetof(PersistRecord, eq_preset) == 13U, "PersistRecord eq_preset must sit at byte 13");
_Static_assert(offsetof(PersistRecord, fav_count) == 14U, "PersistRecord fav_count must sit at byte 14");
_Static_assert(offsetof(PersistRecord, output_route) == 1960U, "PersistRecord output_route must sit at byte 1960");
_Static_assert(offsetof(PersistRecord, screen_timeout_mode) == 1961U, "PersistRecord screen_timeout_mode must sit at byte 1961");
_Static_assert(offsetof(PersistRecord, custom_eq_bands) == 1962U, "PersistRecord custom_eq_bands must sit at byte 1962");
_Static_assert(offsetof(PersistRecord, stereo_balance) == 1967U, "PersistRecord stereo_balance must sit at byte 1967");
_Static_assert(offsetof(PersistRecord, format_filter) == 1968U, "PersistRecord format_filter must sit at byte 1968");
_Static_assert(offsetof(PersistRecord, queue_format_filter) == 1969U, "PersistRecord queue_format_filter must sit at byte 1969");
_Static_assert(offsetof(PersistRecord, tz_offset_min) == 1970U, "PersistRecord tz_offset_min must sit at byte 1970");
_Static_assert(offsetof(PersistRecord, ntp_server_ip) == 1972U, "PersistRecord ntp_server_ip must sit at byte 1972");
_Static_assert(offsetof(PersistRecord, alarm_track_index) == 1976U, "PersistRecord alarm_track_index must sit at byte 1976");
_Static_assert(offsetof(PersistRecord, reserved1) == 1986U, "PersistRecord reserved1 must sit at byte 1986");
_Static_assert(offsetof(PersistRecord, crc32) == 2044U, "PersistRecord crc32 must sit at byte 2044");

#define BKPSRAM_WORDS 1024U
#define BKPSRAM_BYTES 4096U

static uint32_t mock_bkpsram[BKPSRAM_WORDS];
static uint8_t mock_qspi[DISPLAY_QSPI_JOURNAL_BYTES];

static uint32_t bkpsram_reads;
static uint32_t bkpsram_writes;
static uint32_t last_bkpsram_write_offset;
static size_t last_bkpsram_write_words;

static uint32_t qspi_reads;
static uint32_t qspi_writes;
static uint32_t qspi_erases;
static uint32_t last_qspi_erase_offset;
static uint32_t last_qspi_write_offset;
static size_t partial_qspi_write_bytes;

static void reset_storage_media(void)
{
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    memset(mock_qspi, 0xFF, sizeof mock_qspi);
    bkpsram_reads = 0U;
    bkpsram_writes = 0U;
    last_bkpsram_write_offset = UINT32_MAX;
    last_bkpsram_write_words = 0U;
    qspi_reads = 0U;
    qspi_writes = 0U;
    qspi_erases = 0U;
    last_qspi_erase_offset = UINT32_MAX;
    last_qspi_write_offset = UINT32_MAX;
    partial_qspi_write_bytes = 0U;
}

bool display_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count)
{
    size_t i;
    uint32_t word_offset;
    assert(words != NULL);
    assert(word_count == 512U);
    assert((offset_bytes & 3U) == 0U);
    assert(offset_bytes <= BKPSRAM_BYTES && word_count <= (BKPSRAM_BYTES - offset_bytes) / sizeof(uint32_t));
    assert(((uintptr_t)words & 3U) == 0U);
    bkpsram_reads++;
    word_offset = offset_bytes / 4U;
    for (i = 0U; i < word_count; ++i) {
        words[i] = mock_bkpsram[word_offset + i];
    }
    return true;
}

bool display_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count)
{
    size_t i;
    uint32_t word_offset;
    assert(words != NULL);
    assert(word_count == 512U);
    assert((offset_bytes & 3U) == 0U);
    assert(offset_bytes <= BKPSRAM_BYTES && word_count <= (BKPSRAM_BYTES - offset_bytes) / sizeof(uint32_t));
    assert(((uintptr_t)words & 3U) == 0U);
    bkpsram_writes++;
    last_bkpsram_write_offset = offset_bytes;
    last_bkpsram_write_words = word_count;
    word_offset = offset_bytes / 4U;
    for (i = 0U; i < word_count; ++i) {
        mock_bkpsram[word_offset + i] = words[i];
    }
    return true;
}

bool display_qspi_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    uint32_t rel;
    assert(data != NULL && bytes > 0U);
    assert(offset >= DISPLAY_QSPI_JOURNAL_BASE);
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    assert(rel < DISPLAY_QSPI_JOURNAL_BYTES && bytes <= DISPLAY_QSPI_JOURNAL_BYTES - rel);
    qspi_reads++;
    memcpy(data, mock_qspi + rel, bytes);
    return true;
}

bool display_qspi_erase_4k(uint32_t offset)
{
    uint32_t rel;
    assert((offset & 0xFFFU) == 0U);
    assert(offset >= DISPLAY_QSPI_JOURNAL_BASE);
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    assert(rel + 4096U <= DISPLAY_QSPI_JOURNAL_BYTES);
    qspi_erases++;
    last_qspi_erase_offset = offset;
    memset(mock_qspi + rel, 0xFF, 4096U);
    return true;
}

bool display_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    uint32_t rel;
    size_t limit = bytes;
    size_t i;
    assert(data != NULL && bytes > 0U);
    assert(offset >= DISPLAY_QSPI_JOURNAL_BASE);
    rel = offset - DISPLAY_QSPI_JOURNAL_BASE;
    assert(rel < DISPLAY_QSPI_JOURNAL_BYTES && bytes <= DISPLAY_QSPI_JOURNAL_BYTES - rel);
    qspi_writes++;
    last_qspi_write_offset = offset;
    if (partial_qspi_write_bytes != 0U && partial_qspi_write_bytes < limit) {
        limit = partial_qspi_write_bytes;
    }
    for (i = 0U; i < limit; ++i) {
        /* Real NOR flash only clears bits from 1 -> 0 without an erase. */
        mock_qspi[rel + i] &= data[i];
    }
    return partial_qspi_write_bytes == 0U;
}

static void test_defaults_and_blank_media(void)
{
    PersistState state;
    memset(&state, 0xA5, sizeof state);
    persist_defaults(&state);
    assert(state.volume == 40U);
    assert(state.play_mode == 0U);
    assert(state.queue_kind == PERSIST_QUEUE_ALL);
    assert(state.eq_preset == 0U);
    assert(state.output_route == 0U);
    assert(state.screen_timeout_mode == 0U);
    assert(state.fav_count == 0U);
    assert(state.sequence == 0U);
    assert(state.last_track_hash == 0ULL);
    assert(state.queue_hash == 0ULL);
    assert(state.last_position_ms == 0U);
    assert(state.last_duration_ms == 0U);
    assert(state.last_title[0] == '\0');
    assert(state.last_artist[0] == '\0');
    assert(state.tz_offset_min == PERSIST_DEFAULT_TZ_MIN);
    assert(state.ntp_server_ip == 0U);
    assert(state.alarm_enabled == 0U);
    assert(state.alarm_hour == PERSIST_DEFAULT_ALARM_HOUR);
    assert(state.alarm_minute == PERSIST_DEFAULT_ALARM_MINUTE);
    assert(state.alarm_repeat == 1U);
    assert(state.alarm_source == 0U);
    assert(state.alarm_volume == PERSIST_DEFAULT_ALARM_VOLUME);
    assert(state.alarm_track_index == 0U);

    reset_storage_media();
    memset(&state, 0x5A, sizeof state);
    assert(!persist_load(&state));
    assert(state.volume == 40U);
    assert(state.play_mode == 0U);
    assert(state.fav_count == 0U);
    assert(bkpsram_reads == 2U);
    assert(qspi_reads == 4U);
}

static void test_bkpsram_ping_pong_and_power_hierarchy(void)
{
    PersistState saved;
    PersistState loaded;
    bool fav = false;

    reset_storage_media();
    persist_defaults(&saved);
    saved.volume = 55U;
    saved.play_mode = 2U;
    saved.queue_kind = PERSIST_QUEUE_FOLDER;
    saved.last_track_hash = UINT64_C(0x123456789ABCDEF0);
    saved.queue_hash = UINT64_C(0x0FEDCBA987654321);
    saved.last_position_ms = 12000U;
    saved.last_duration_ms = 240000U;
    strcpy_s(saved.last_title, sizeof saved.last_title, "\xE5\xA4\x9C\xE6\x9B\xB2");
    strcpy_s(saved.last_artist, sizeof saved.last_artist, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6");
    assert(persist_toggle_favorite(&saved, UINT64_C(0xAAAA111122223333), &fav) && fav);

    /* Commit baseline state (seq 1) to both BKPSRAM slot 0 and QSPI slot 0. */
    assert(persist_save(&saved, true));
    assert(saved.sequence == 1U);
    assert(bkpsram_writes == 1U && last_bkpsram_write_offset == 0U && last_bkpsram_write_words == 512U);
    assert(qspi_writes == 1U && last_qspi_write_offset == DISPLAY_QSPI_JOURNAL_BASE);
    assert(qspi_erases == 0U);

    /* Live 5s checkpoint #1 (flush_flash = false): writes BKPSRAM slot 1 (offset 2048), zero QSPI I/O. */
    qspi_reads = 0U;
    qspi_writes = 0U;
    qspi_erases = 0U;
    saved.last_position_ms = 17000U;
    assert(persist_save(&saved, false));
    assert(saved.sequence == 2U);
    assert(bkpsram_writes == 2U && last_bkpsram_write_offset == 2048U && last_bkpsram_write_words == 512U);
    assert(qspi_reads == 0U && qspi_writes == 0U && qspi_erases == 0U);

    /* Live 5s checkpoint #2 (flush_flash = false): alternates back to BKPSRAM slot 0 (offset 0). */
    saved.last_position_ms = 22000U;
    saved.volume = 68U;
    assert(persist_save(&saved, false));
    assert(saved.sequence == 3U);
    assert(bkpsram_writes == 3U && last_bkpsram_write_offset == 0U && last_bkpsram_write_words == 512U);
    assert(qspi_reads == 0U && qspi_writes == 0U && qspi_erases == 0U);

    /* Warm MCU reset: BKPSRAM has seq 3 while QSPI has seq 1 -> BKPSRAM wins. */
    assert(persist_load(&loaded));
    assert(loaded.sequence == 3U);
    assert(loaded.last_position_ms == 22000U);
    assert(loaded.volume == 68U);
    assert(strcmp(loaded.last_title, "\xE5\xA4\x9C\xE6\x9B\xB2") == 0);
    assert(strcmp(loaded.last_artist, "\xE5\x91\xA8\xE6\x9D\xB0\xE4\xBC\xA6") == 0);
    assert(loaded.fav_count == 1U && persist_is_favorite(&loaded, UINT64_C(0xAAAA111122223333)));

    /* Corrupt newest BKPSRAM slot 0 (mid-write reset): falls back to BKPSRAM slot 1 (seq 2). */
    mock_bkpsram[511] ^= UINT32_C(0x00000001);
    assert(persist_load(&loaded));
    assert(loaded.sequence == 2U);
    assert(loaded.last_position_ms == 17000U);
    assert(loaded.volume == 55U);

    /* Simulate full USB power-off (BKPSRAM wiped to 0x00): recovers QSPI slot 0 (seq 1). */
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.sequence == 1U);
    assert(loaded.last_position_ms == 12000U);
    assert(loaded.volume == 55U);
}

static void test_qspi_four_slot_ping_pong_and_power_loss(void)
{
    PersistState state;
    PersistState loaded;

    reset_storage_media();
    persist_defaults(&state);

    /* Flush 1 -> subsector A slot 0 (0x00FFE000), blank flash requires 0 erases. */
    state.volume = 10U;
    state.last_position_ms = 1000U;
    assert(persist_save(&state, true));
    assert(qspi_erases == 0U);
    assert(qspi_writes == 1U && last_qspi_write_offset == 0x00FFE000U);

    /* Flush 2 -> subsector A slot 1 (0x00FFE800), already-erased second half -> 0 erases! */
    state.volume = 20U;
    state.last_position_ms = 2000U;
    assert(persist_save(&state, true));
    assert(qspi_erases == 0U);
    assert(qspi_writes == 2U && last_qspi_write_offset == 0x00FFE800U);

    /* Flush 3 -> rolls to subsector B (0x00FFF000): erases ONLY 0x00FFF000, writes slot 2. */
    state.volume = 30U;
    state.last_position_ms = 3000U;
    assert(persist_save(&state, true));
    assert(qspi_erases == 1U && last_qspi_erase_offset == 0x00FFF000U);
    assert(qspi_writes == 3U && last_qspi_write_offset == 0x00FFF000U);
    /* Subsector A slots 0 & 1 remain intact in flash! */
    assert(((const PersistRecord *)mock_qspi)->magic == PERSIST_MAGIC);

    /* Flush 4 -> subsector B slot 3 (0x00FFF800), already-erased second half -> 0 additional erases! */
    state.volume = 40U;
    state.last_position_ms = 4000U;
    assert(persist_save(&state, true));
    assert(qspi_erases == 1U);
    assert(qspi_writes == 4U && last_qspi_write_offset == 0x00FFF800U);

    /* Flush 5 -> rolls back to subsector A (0x00FFE000): erases ONLY 0x00FFE000, writes slot 0. */
    state.volume = 50U;
    state.last_position_ms = 5000U;
    assert(persist_save(&state, true));
    assert(qspi_erases == 2U && last_qspi_erase_offset == 0x00FFE000U);
    assert(qspi_writes == 5U && last_qspi_write_offset == 0x00FFE000U);
    /* Subsector B slots 2 & 3 remain intact in flash! */
    assert(((const PersistRecord *)(mock_qspi + 4096U))->magic == PERSIST_MAGIC);

    /* Simulate mid-write power loss while writing slot 1 (0x00FFE800), plus BKPSRAM loss. */
    partial_qspi_write_bytes = 300U;
    state.volume = 60U;
    state.last_position_ms = 6000U;
    assert(!persist_save(&state, true));
    partial_qspi_write_bytes = 0U;
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);

    /* Boot recovery skips torn slot 1 and recovers valid CRC-32 slot 0 (volume = 50, pos = 5000). */
    assert(persist_load(&loaded));
    assert(loaded.volume == 50U && loaded.last_position_ms == 5000U && loaded.sequence == 5U);

    /* Next flush sees slot 1 is dirty (partially programmed) so it rolls cleanly to subsector B! */
    loaded.volume = 70U;
    loaded.last_position_ms = 7000U;
    assert(persist_save(&loaded, true));
    assert(qspi_erases == 3U && last_qspi_erase_offset == 0x00FFF000U);
    assert(last_qspi_write_offset == 0x00FFF000U);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&state));
    assert(state.volume == 70U && state.last_position_ms == 7000U && state.sequence == 6U);
}

static void test_favorites_operations(void)
{
    PersistState state;
    bool now_fav = true;
    uint16_t i;

    persist_defaults(&state);

    /* Reject 0ULL hash and NULL arguments. */
    assert(!persist_is_favorite(NULL, 1ULL));
    assert(!persist_is_favorite(&state, 0ULL));
    assert(!persist_toggle_favorite(NULL, 1ULL, &now_fav) && !now_fav);
    assert(!persist_toggle_favorite(&state, 0ULL, &now_fav) && !now_fav);
    assert(state.fav_count == 0U);

    /* Add 3 tracks, verify order and duplicate prevention / middle removal compaction. */
    assert(persist_toggle_favorite(&state, UINT64_C(0x101), &now_fav) && now_fav);
    assert(persist_toggle_favorite(&state, UINT64_C(0x202), &now_fav) && now_fav);
    assert(persist_toggle_favorite(&state, UINT64_C(0x303), &now_fav) && now_fav);
    assert(state.fav_count == 3U);
    assert(persist_is_favorite(&state, UINT64_C(0x101)));
    assert(persist_is_favorite(&state, UINT64_C(0x202)));
    assert(persist_is_favorite(&state, UINT64_C(0x303)));

    /* Toggling middle item removes it and compacts remaining items without duplicates. */
    assert(persist_toggle_favorite(&state, UINT64_C(0x202), &now_fav) && !now_fav);
    assert(state.fav_count == 2U);
    assert(!persist_is_favorite(&state, UINT64_C(0x202)));
    assert(state.fav_hashes[0] == UINT64_C(0x101));
    assert(state.fav_hashes[1] == UINT64_C(0x303));
    assert(state.fav_hashes[2] == 0ULL);

    /* Fill up to PERSIST_MAX_FAVORITES (208) and verify cap rejection on #209. */
    persist_defaults(&state);
    for (i = 0U; i < PERSIST_MAX_FAVORITES; ++i) {
        assert(persist_toggle_favorite(&state, (uint64_t)(1000U + i), &now_fav) && now_fav);
    }
    assert(state.fav_count == PERSIST_MAX_FAVORITES);
    assert(!persist_toggle_favorite(&state, UINT64_C(999999), &now_fav) && !now_fav);
    assert(state.fav_count == PERSIST_MAX_FAVORITES);
    assert(!persist_is_favorite(&state, UINT64_C(999999)));

    /* Removing one makes room for #209. */
    assert(persist_toggle_favorite(&state, UINT64_C(1050), &now_fav) && !now_fav);
    assert(state.fav_count == PERSIST_MAX_FAVORITES - 1U);
    assert(persist_toggle_favorite(&state, UINT64_C(999999), NULL));
    assert(state.fav_count == PERSIST_MAX_FAVORITES);
    assert(persist_is_favorite(&state, UINT64_C(999999)));
}

static void test_validation_and_sequence_wrap(void)
{
    PersistState state;
    PersistState loaded;

    reset_storage_media();
    persist_defaults(&state);
    state.sequence = UINT32_MAX - 1U;
    state.volume = 33U;
    assert(persist_save(&state, false));
    assert(state.sequence == UINT32_MAX);

    state.volume = 44U;
    assert(persist_save(&state, false));
    assert(state.sequence == 0U);
    assert(persist_load(&loaded) && loaded.sequence == 0U && loaded.volume == 44U);

    state.volume = 55U;
    assert(persist_save(&state, false));
    assert(state.sequence == 1U);
    assert(persist_load(&loaded) && loaded.sequence == 1U && loaded.volume == 55U);

    /* Reject out-of-range volume / play_mode / queue_kind / fav_count in persist_save. */
    state.volume = 101U;
    assert(!persist_save(&state, false));
    state.volume = 50U;
    state.play_mode = 4U;
    assert(!persist_save(&state, false));
    state.play_mode = 0U;
    state.queue_kind = (uint8_t)PERSIST_QUEUE_FORMAT + 1U;
    assert(!persist_save(&state, false));
    state.queue_kind = 0U;
    state.fav_count = PERSIST_MAX_FAVORITES + 1U;
    assert(!persist_save(&state, false));
    state.fav_count = 0U;
    state.eq_preset = 5U;
    assert(!persist_save(&state, false));
    state.eq_preset = 0U;
    state.custom_eq_bands[0] = 13;
    assert(!persist_save(&state, false));
    state.custom_eq_bands[0] = -13;
    assert(!persist_save(&state, false));
    state.custom_eq_bands[0] = 0;
    state.stereo_balance = 13;
    assert(!persist_save(&state, false));
    state.stereo_balance = -13;
    assert(!persist_save(&state, false));
    state.stereo_balance = 0;
    state.output_route = 3U;
    assert(!persist_save(&state, false));
    state.output_route = 0U;
    state.screen_timeout_mode = (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT;
    assert(persist_save(&state, false));
    state.screen_timeout_mode = 4U;
    assert(!persist_save(&state, false));
}

static uint32_t test_crc32_bytes(const uint8_t *data, size_t bytes)
{
    uint32_t crc = UINT32_MAX;
    size_t i;
    for (i = 0U; i < bytes; ++i) {
        uint32_t b;
        crc ^= data[i];
        for (b = 0U; b < 8U; ++b) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0U ? UINT32_C(0xEDB88320) : 0U);
        }
    }
    return crc ^ UINT32_MAX;
}

static void test_eq_and_route_persistence_and_legacy_v1(void)
{
    PersistState saved;
    PersistState loaded;
    PersistRecord raw;
    uint8_t eq;
    uint8_t route;

    /* Round-trip every valid eq_preset (0..4) and output_route (0..2) across BKPSRAM and cold QSPI. */
    for (eq = 0U; eq <= 4U; ++eq) {
        for (route = 0U; route <= 2U; ++route) {
            reset_storage_media();
            persist_defaults(&saved);
            saved.volume = 62U;
            saved.eq_preset = eq;
            saved.output_route = route;
            saved.custom_eq_bands[0] = 6;
            saved.custom_eq_bands[1] = 2;
            saved.custom_eq_bands[2] = -3;
            saved.custom_eq_bands[3] = 4;
            saved.custom_eq_bands[4] = -5;
            saved.stereo_balance = -4;
            assert(persist_save(&saved, true));
            assert(persist_load(&loaded));
            assert(loaded.eq_preset == eq && loaded.output_route == route);
            assert(memcmp(loaded.custom_eq_bands, saved.custom_eq_bands, sizeof saved.custom_eq_bands) == 0);
            assert(loaded.stereo_balance == -4);

            memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
            assert(persist_load(&loaded));
            assert(loaded.eq_preset == eq && loaded.output_route == route);
            assert(memcmp(loaded.custom_eq_bands, saved.custom_eq_bands, sizeof saved.custom_eq_bands) == 0);
            assert(loaded.stereo_balance == -4);
        }
    }

    /* Legacy v1 record with 0 in former reserved0 (byte 13) and reserved1[0] (byte 1960) loads as Flat + HP. */
    reset_storage_media();
    memset(&raw, 0, sizeof raw);
    raw.magic = PERSIST_MAGIC;
    raw.version = PERSIST_VERSION;
    raw.volume = 48U;
    raw.play_mode = 1U;
    raw.sequence = 7U;
    raw.queue_kind = (uint8_t)PERSIST_QUEUE_ALL;
    assert(((const uint8_t *)&raw)[13] == 0U && ((const uint8_t *)&raw)[1960] == 0U);
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(persist_load(&loaded));
    assert(loaded.sequence == 7U && loaded.volume == 48U && loaded.play_mode == 1U);
    assert(loaded.eq_preset == 0U && loaded.output_route == 0U);

    /* Out-of-range eq_preset (> 4), output_route (> 2), custom EQ, or balance in raw record is rejected even with valid CRC-32. */
    reset_storage_media();
    raw.eq_preset = 5U;
    raw.output_route = 0U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    reset_storage_media();
    raw.eq_preset = 4U;
    raw.custom_eq_bands[2] = 13;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    reset_storage_media();
    raw.custom_eq_bands[2] = 0;
    raw.stereo_balance = -13;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));
    raw.stereo_balance = 0;

    reset_storage_media();
    raw.eq_preset = 2U;
    raw.output_route = 3U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));
}

static void test_screen_timeout_persistence_and_legacy_v1(void)
{
    PersistState saved;
    PersistState loaded;
    PersistRecord raw;
    uint8_t timeout_mode;

    assert((uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT == 3U);

    /* Round-trip every valid screen_timeout_mode (0..3, including AMBIENT) across BKPSRAM and cold QSPI. */
    for (timeout_mode = 0U; timeout_mode <= (uint8_t)PERSIST_SCREEN_TIMEOUT_AMBIENT; ++timeout_mode) {
        reset_storage_media();
        persist_defaults(&saved);
        saved.volume = 58U;
        saved.screen_timeout_mode = timeout_mode;
        assert(persist_save(&saved, true));
        assert(persist_load(&loaded));
        assert(loaded.screen_timeout_mode == timeout_mode);

        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.screen_timeout_mode == timeout_mode);
    }

    /* Zero-filled legacy v1 record (byte 1961 == 0) loads as screen_timeout_mode == 0 (60s). */
    reset_storage_media();
    memset(&raw, 0, sizeof raw);
    raw.magic = PERSIST_MAGIC;
    raw.version = PERSIST_VERSION;
    raw.volume = 45U;
    raw.sequence = 11U;
    raw.queue_kind = (uint8_t)PERSIST_QUEUE_ALL;
    assert(((const uint8_t *)&raw)[1961] == 0U);
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(persist_load(&loaded));
    assert(loaded.sequence == 11U && loaded.volume == 45U);
    assert(loaded.screen_timeout_mode == 0U);

    /* Out-of-range screen_timeout_mode (>= 4) in raw record is rejected and defaults cleanly. */
    reset_storage_media();
    raw.screen_timeout_mode = 4U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));
    assert(loaded.screen_timeout_mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_60S);

    reset_storage_media();
    raw.screen_timeout_mode = 0xFFU;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));
    assert(loaded.screen_timeout_mode == (uint8_t)PERSIST_SCREEN_TIMEOUT_60S);
}

static void test_format_filter_persistence_and_legacy_v1(void)
{
    PersistState saved;
    PersistState loaded;
    PersistRecord raw;
    uint8_t fmt;

    assert((uint8_t)PERSIST_QUEUE_FORMAT == 4U);
    assert(PERSIST_MAX_FORMAT_FILTER == 6U);

    /* Round-trip every valid format_filter and queue_format_filter (0..6) plus PERSIST_QUEUE_FORMAT. */
    for (fmt = 0U; fmt <= PERSIST_MAX_FORMAT_FILTER; ++fmt) {
        reset_storage_media();
        persist_defaults(&saved);
        assert(saved.format_filter == 0U && saved.queue_format_filter == 0U);
        saved.volume = 62U;
        saved.queue_kind = (uint8_t)PERSIST_QUEUE_FORMAT;
        saved.format_filter = fmt;
        saved.queue_format_filter = (uint8_t)(PERSIST_MAX_FORMAT_FILTER - fmt);
        assert(persist_save(&saved, true));
        assert(persist_load(&loaded));
        assert(loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FORMAT);
        assert(loaded.format_filter == fmt);
        assert(loaded.queue_format_filter == (uint8_t)(PERSIST_MAX_FORMAT_FILTER - fmt));

        memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
        assert(persist_load(&loaded));
        assert(loaded.queue_kind == (uint8_t)PERSIST_QUEUE_FORMAT);
        assert(loaded.format_filter == fmt);
        assert(loaded.queue_format_filter == (uint8_t)(PERSIST_MAX_FORMAT_FILTER - fmt));
    }

    /* Review Focus #2: legacy v1 record with zeroed bytes 1968..1969 loads cleanly as (0, 0). */
    reset_storage_media();
    memset(&raw, 0, sizeof raw);
    raw.magic = PERSIST_MAGIC;
    raw.version = PERSIST_VERSION;
    raw.volume = 50U;
    raw.sequence = 19U;
    raw.queue_kind = (uint8_t)PERSIST_QUEUE_ALL;
    assert(((const uint8_t *)&raw)[1968] == 0U && ((const uint8_t *)&raw)[1969] == 0U);
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(persist_load(&loaded));
    assert(loaded.sequence == 19U && loaded.format_filter == 0U && loaded.queue_format_filter == 0U);

    /* Review Focus #2: out-of-range format_filter, queue_format_filter, or queue_kind rejected even with valid CRC. */
    reset_storage_media();
    raw.format_filter = PERSIST_MAX_FORMAT_FILTER + 1U;
    raw.queue_format_filter = 0U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    reset_storage_media();
    raw.format_filter = 0U;
    raw.queue_format_filter = PERSIST_MAX_FORMAT_FILTER + 1U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    reset_storage_media();
    raw.queue_format_filter = 0U;
    raw.queue_kind = (uint8_t)PERSIST_QUEUE_FORMAT + 1U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);
    memcpy(mock_bkpsram, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    persist_defaults(&saved);
    saved.format_filter = PERSIST_MAX_FORMAT_FILTER + 1U;
    assert(!persist_save(&saved, false));
    saved.format_filter = 0U;
    saved.queue_format_filter = PERSIST_MAX_FORMAT_FILTER + 1U;
    assert(!persist_save(&saved, false));
}

static void test_clock_and_alarm_persistence_and_legacy_v1(void)
{
    PersistState saved;
    PersistState loaded;
    PersistRecord raw;
    const uint8_t *raw_bytes;
    size_t i;

    /* Review Focus #5: genuine legacy Phase 1 PersistRecord with bytes 1970..2043 all 0x00. */
    reset_storage_media();
    memset(&raw, 0, sizeof raw);
    raw.magic = PERSIST_MAGIC;
    raw.version = PERSIST_VERSION;
    raw.volume = 66U;
    raw.play_mode = 2U;
    raw.sequence = 25U;
    raw.queue_kind = (uint8_t)PERSIST_QUEUE_FAVORITES;
    raw.eq_preset = 3U;
    raw.fav_count = 2U;
    raw.fav_hashes[0] = UINT64_C(0x1111222233334444);
    raw.fav_hashes[1] = UINT64_C(0x5555666677778888);
    strcpy_s(raw.last_title, sizeof raw.last_title, "LegacyTrack");
    raw_bytes = (const uint8_t *)&raw;
    for (i = 1970U; i <= 2043U; ++i) {
        assert(raw_bytes[i] == 0U);
    }
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    memcpy(mock_qspi, &raw, sizeof raw);

    assert(persist_load(&loaded));
    assert(loaded.sequence == 25U);
    assert(loaded.volume == 66U);
    assert(loaded.eq_preset == 3U);
    assert(loaded.fav_count == 2U);
    assert(persist_is_favorite(&loaded, UINT64_C(0x1111222233334444)));
    assert(persist_is_favorite(&loaded, UINT64_C(0x5555666677778888)));
    assert(strcmp(loaded.last_title, "LegacyTrack") == 0);
    assert(loaded.tz_offset_min == PERSIST_DEFAULT_TZ_MIN);
    assert(loaded.ntp_server_ip == 0U);
    assert(loaded.alarm_enabled == 0U);
    assert(loaded.alarm_hour == 7U);
    assert(loaded.alarm_minute == 30U);
    assert(loaded.alarm_repeat == 1U);
    assert(loaded.alarm_source == 0U);
    assert(loaded.alarm_volume == 55U);
    assert(loaded.alarm_track_index == 0U);

    /* Explicit tz_offset_min == 0 (UTC+0) saves with PERSIST_TIME_FLAG_TZ_VALID and loads back as 0. */
    reset_storage_media();
    persist_defaults(&saved);
    saved.tz_offset_min = 0;
    assert(persist_save(&saved, true));
    assert((((const PersistRecord *)mock_bkpsram)->time_flags & PERSIST_TIME_FLAG_TZ_VALID) != 0U);
    assert(persist_load(&loaded));
    assert(loaded.tz_offset_min == 0);
    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.tz_offset_min == 0);

    /* Round-trip custom TZ, NTP IP, and alarm fields across BKPSRAM & QSPI. */
    reset_storage_media();
    persist_defaults(&saved);
    saved.tz_offset_min = -300;
    saved.ntp_server_ip = UINT32_C(0xCB6B0658);
    saved.alarm_enabled = 1U;
    saved.alarm_hour = 6U;
    saved.alarm_minute = 45U;
    saved.alarm_repeat = 2U;
    saved.alarm_source = 2U;
    saved.alarm_track_index = 42U;
    saved.alarm_volume = 70U;
    assert(persist_save(&saved, true));
    assert(persist_load(&loaded));
    assert(loaded.tz_offset_min == -300);
    assert(loaded.ntp_server_ip == UINT32_C(0xCB6B0658));
    assert(loaded.alarm_enabled == 1U);
    assert(loaded.alarm_hour == 6U);
    assert(loaded.alarm_minute == 45U);
    assert(loaded.alarm_repeat == 2U);
    assert(loaded.alarm_source == 2U);
    assert(loaded.alarm_track_index == 42U);
    assert(loaded.alarm_volume == 70U);

    memset(mock_bkpsram, 0x00, sizeof mock_bkpsram);
    assert(persist_load(&loaded));
    assert(loaded.tz_offset_min == -300);
    assert(loaded.ntp_server_ip == UINT32_C(0xCB6B0658));
    assert(loaded.alarm_enabled == 1U);
    assert(loaded.alarm_hour == 6U);
    assert(loaded.alarm_minute == 45U);
    assert(loaded.alarm_repeat == 2U);
    assert(loaded.alarm_source == 2U);
    assert(loaded.alarm_track_index == 42U);
    assert(loaded.alarm_volume == 70U);

    /* Reject out-of-range clock/alarm fields in persist_save(). */
    persist_defaults(&saved);
    saved.tz_offset_min = 841;
    assert(!persist_save(&saved, false));
    saved.tz_offset_min = -721;
    assert(!persist_save(&saved, false));
    saved.tz_offset_min = 480;
    saved.alarm_enabled = 2U;
    assert(!persist_save(&saved, false));
    saved.alarm_enabled = 1U;
    saved.alarm_hour = 24U;
    assert(!persist_save(&saved, false));
    saved.alarm_hour = 7U;
    saved.alarm_minute = 60U;
    assert(!persist_save(&saved, false));
    saved.alarm_minute = 30U;
    saved.alarm_repeat = 3U;
    assert(!persist_save(&saved, false));
    saved.alarm_repeat = 1U;
    saved.alarm_source = 3U;
    assert(!persist_save(&saved, false));
    saved.alarm_source = 0U;
    saved.alarm_volume = 101U;
    assert(!persist_save(&saved, false));
    saved.alarm_volume = 9U;
    assert(!persist_save(&saved, false));
    saved.alarm_volume = 0U;
    assert(!persist_save(&saved, false));

    /* Reject invalid raw PersistRecord fields even with valid CRC32. */
    memset(&raw, 0, sizeof raw);
    raw.magic = PERSIST_MAGIC;
    raw.version = PERSIST_VERSION;
    raw.volume = 50U;
    raw.time_flags = PERSIST_TIME_FLAG_TZ_VALID;
    raw.tz_offset_min = 841;
    raw.alarm_volume = 55U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.tz_offset_min = 0;
    raw.alarm_hour = 24U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_hour = 7U;
    raw.alarm_minute = 60U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_minute = 30U;
    raw.alarm_repeat = 3U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_repeat = 1U;
    raw.alarm_source = 3U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_source = 0U;
    raw.alarm_volume = 101U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_volume = 5U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_volume = 0U;
    raw.alarm_enabled = 1U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_enabled = 0U;
    raw.alarm_volume = 55U;
    raw.alarm_reserved = 1U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));

    raw.alarm_reserved = 0U;
    raw.time_flags = 0x02U;
    raw.crc32 = test_crc32_bytes((const uint8_t *)&raw, offsetof(PersistRecord, crc32));
    reset_storage_media();
    memcpy(mock_qspi, &raw, sizeof raw);
    assert(!persist_load(&loaded));
}

int main(void)
{
    test_defaults_and_blank_media();
    test_bkpsram_ping_pong_and_power_hierarchy();
    test_qspi_four_slot_ping_pong_and_power_loss();
    test_favorites_operations();
    test_validation_and_sequence_wrap();
    test_eq_and_route_persistence_and_legacy_v1();
    test_screen_timeout_persistence_and_legacy_v1();
    test_format_filter_persistence_and_legacy_v1();
    test_clock_and_alarm_persistence_and_legacy_v1();
    puts("PASS: persist_store hybrid BKPSRAM/QSPI journal and favorites verified");
    return 0;
}
