#include "persist_store.h"
#include <string.h>
#include "display.h"
#include "text_encoding.h"

#define PERSIST_RECORD_WORDS     (PERSIST_RECORD_BYTES / sizeof(uint32_t))
#define PERSIST_BKPSRAM_SLOTS    2U
#define PERSIST_QSPI_SLOTS       4U
#define PERSIST_SUBSECTOR_BYTES  4096U
#define PERSIST_DEFAULT_VOLUME   40U
#define PERSIST_MAX_VOLUME       100U
#define PERSIST_MAX_PLAY_MODE    3U
#define PERSIST_MAX_EQ_PRESET    4U
#define PERSIST_MAX_OUTPUT_ROUTE 2U
#define PERSIST_MAX_SCREEN_TIMEOUT_MODE 3U
#define PERSIST_EQ_MIN_DB        (-12)
#define PERSIST_EQ_MAX_DB        12
#define PERSIST_BALANCE_MIN_DB   (-12)
#define PERSIST_BALANCE_MAX_DB   12
#define PERSIST_MAX_ALARM_HOUR   23U
#define PERSIST_MAX_ALARM_MINUTE 59U
#define PERSIST_MAX_ALARM_REPEAT 2U
#define PERSIST_MAX_ALARM_SOURCE 2U
#define PERSIST_DEFAULT_ALARM_REPEAT 1U
#define PERSIST_DEFAULT_ALARM_SOURCE 0U

_Static_assert(sizeof(PersistRecord) == PERSIST_RECORD_BYTES, "PersistRecord must be 2048 bytes");
_Static_assert((PERSIST_RECORD_BYTES % sizeof(uint32_t)) == 0U, "PersistRecord must be word multiple");
_Static_assert(offsetof(PersistRecord, eq_preset) == 13U, "PersistRecord eq_preset offset mismatch");
_Static_assert(offsetof(PersistRecord, output_route) == 1960U, "PersistRecord output_route offset mismatch");
_Static_assert(offsetof(PersistRecord, screen_timeout_mode) == 1961U, "PersistRecord screen_timeout_mode offset mismatch");
_Static_assert(offsetof(PersistRecord, custom_eq_bands) == 1962U, "PersistRecord custom_eq_bands offset mismatch");
_Static_assert(offsetof(PersistRecord, stereo_balance) == 1967U, "PersistRecord stereo_balance offset mismatch");
_Static_assert(offsetof(PersistRecord, format_filter) == 1968U, "PersistRecord format_filter offset mismatch");
_Static_assert(offsetof(PersistRecord, queue_format_filter) == 1969U, "PersistRecord queue_format_filter offset mismatch");
_Static_assert(offsetof(PersistRecord, tz_offset_min) == 1970U, "PersistRecord tz_offset_min offset mismatch");
_Static_assert(offsetof(PersistRecord, ntp_server_ip) == 1972U, "PersistRecord ntp_server_ip offset mismatch");
_Static_assert(offsetof(PersistRecord, alarm_track_index) == 1976U, "PersistRecord alarm_track_index offset mismatch");
_Static_assert(offsetof(PersistRecord, reserved1) == 1986U, "PersistRecord reserved1 offset mismatch");
_Static_assert(offsetof(PersistRecord, crc32) == 2044U, "PersistRecord crc32 offset mismatch");
_Static_assert(DISPLAY_QSPI_JOURNAL_BYTES == PERSIST_QSPI_SLOTS * PERSIST_RECORD_BYTES,
               "QSPI journal must hold 4 PersistRecord slots");

_Alignas(uint64_t) static PersistRecord scratch;

#ifdef _MSC_VER
/* External linkage is required by MSVC /alternatename weak-symbol fallback resolution. */
bool persist_default_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count);
bool persist_default_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count);
bool persist_default_qspi_read(uint32_t offset, uint8_t *data, size_t bytes);
bool persist_default_qspi_erase_4k(uint32_t offset);
bool persist_default_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes);

bool persist_default_bkpsram_read_words(uint32_t offset_bytes, uint32_t *words, size_t word_count)
{
    (void)offset_bytes;
    (void)words;
    (void)word_count;
    return false;
}

bool persist_default_bkpsram_write_words(uint32_t offset_bytes, const uint32_t *words, size_t word_count)
{
    (void)offset_bytes;
    (void)words;
    (void)word_count;
    return false;
}

bool persist_default_qspi_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    (void)offset;
    (void)data;
    (void)bytes;
    return false;
}

bool persist_default_qspi_erase_4k(uint32_t offset)
{
    (void)offset;
    return false;
}

bool persist_default_qspi_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    (void)offset;
    (void)data;
    (void)bytes;
    return false;
}

#ifdef _M_IX86
#pragma comment(linker, "/alternatename:_display_bkpsram_read_words=_persist_default_bkpsram_read_words")
#pragma comment(linker, "/alternatename:_display_bkpsram_write_words=_persist_default_bkpsram_write_words")
#pragma comment(linker, "/alternatename:_display_qspi_read=_persist_default_qspi_read")
#pragma comment(linker, "/alternatename:_display_qspi_erase_4k=_persist_default_qspi_erase_4k")
#pragma comment(linker, "/alternatename:_display_qspi_write=_persist_default_qspi_write")
#else
#pragma comment(linker, "/alternatename:display_bkpsram_read_words=persist_default_bkpsram_read_words")
#pragma comment(linker, "/alternatename:display_bkpsram_write_words=persist_default_bkpsram_write_words")
#pragma comment(linker, "/alternatename:display_qspi_read=persist_default_qspi_read")
#pragma comment(linker, "/alternatename:display_qspi_erase_4k=persist_default_qspi_erase_4k")
#pragma comment(linker, "/alternatename:display_qspi_write=persist_default_qspi_write")
#endif
#endif

static uint32_t persist_crc32(const uint8_t *data, size_t bytes)
{
    static const uint32_t crc_nibble[16] = {
        UINT32_C(0x00000000), UINT32_C(0x1DB71064), UINT32_C(0x3B6E20C8), UINT32_C(0x26D930AC),
        UINT32_C(0x76DC4190), UINT32_C(0x6B6B51F4), UINT32_C(0x4DB26158), UINT32_C(0x5005713C),
        UINT32_C(0xEDB88320), UINT32_C(0xF00F9344), UINT32_C(0xD6D6A3E8), UINT32_C(0xCB61B38C),
        UINT32_C(0x9B64C2B0), UINT32_C(0x86D3D2D4), UINT32_C(0xA00AE278), UINT32_C(0xBDBDF21C)
    };
    uint32_t value = UINT32_MAX;
    size_t index;
    for (index = 0U; index < bytes; ++index) {
        uint8_t byte = data[index];
        value = (value >> 4U) ^ crc_nibble[(value ^ byte) & 0x0FU];
        value = (value >> 4U) ^ crc_nibble[(value ^ (byte >> 4U)) & 0x0FU];
    }
    return value ^ UINT32_MAX;
}

static bool valid_utf8_field(const char *buf, size_t capacity)
{
    size_t len = 0U;
    while (len < capacity && buf[len] != '\0') {
        ++len;
    }
    if (len >= capacity) {
        return false;
    }
    return text_utf8_valid(buf, len);
}

static bool seq_newer(uint32_t candidate, uint32_t current)
{
    uint32_t diff = candidate - current;
    return diff != 0U && (diff & UINT32_C(0x80000000)) == 0U;
}

static bool audio_tuning_valid(const int8_t bands[PERSIST_EQ_BANDS], int8_t balance)
{
    uint32_t i;
    if (balance < PERSIST_BALANCE_MIN_DB || balance > PERSIST_BALANCE_MAX_DB) {
        return false;
    }
    for (i = 0U; i < PERSIST_EQ_BANDS; ++i) {
        if (bands[i] < PERSIST_EQ_MIN_DB || bands[i] > PERSIST_EQ_MAX_DB) {
            return false;
        }
    }
    return true;
}

static bool state_valid(const PersistState *state)
{
    uint16_t i;
    if (state == NULL ||
        state->volume > PERSIST_MAX_VOLUME ||
        state->play_mode > PERSIST_MAX_PLAY_MODE ||
        state->queue_kind > (uint8_t)PERSIST_QUEUE_FORMAT ||
        state->eq_preset > PERSIST_MAX_EQ_PRESET ||
        state->output_route > PERSIST_MAX_OUTPUT_ROUTE ||
        state->screen_timeout_mode > PERSIST_MAX_SCREEN_TIMEOUT_MODE ||
        state->format_filter > PERSIST_MAX_FORMAT_FILTER ||
        state->queue_format_filter > PERSIST_MAX_FORMAT_FILTER ||
        state->tz_offset_min < PERSIST_MIN_TZ_MIN ||
        state->tz_offset_min > PERSIST_MAX_TZ_MIN ||
        state->alarm_enabled > 1U ||
        state->alarm_hour > PERSIST_MAX_ALARM_HOUR ||
        state->alarm_minute > PERSIST_MAX_ALARM_MINUTE ||
        state->alarm_repeat > PERSIST_MAX_ALARM_REPEAT ||
        state->alarm_source > PERSIST_MAX_ALARM_SOURCE ||
        state->alarm_volume < PERSIST_MIN_ALARM_VOLUME ||
        state->alarm_volume > PERSIST_MAX_VOLUME ||
        !audio_tuning_valid(state->custom_eq_bands, state->stereo_balance) ||
        state->fav_count > PERSIST_MAX_FAVORITES ||
        !valid_utf8_field(state->last_title, sizeof state->last_title) ||
        !valid_utf8_field(state->last_artist, sizeof state->last_artist)) {
        return false;
    }
    for (i = 0U; i < state->fav_count; ++i) {
        if (state->fav_hashes[i] == 0ULL) {
            return false;
        }
    }
    return true;
}

static bool record_valid(const PersistRecord *rec)
{
    uint16_t i;
    if (rec->magic != PERSIST_MAGIC ||
        rec->version != PERSIST_VERSION ||
        rec->volume > PERSIST_MAX_VOLUME ||
        rec->play_mode > PERSIST_MAX_PLAY_MODE ||
        rec->queue_kind > (uint8_t)PERSIST_QUEUE_FORMAT ||
        rec->eq_preset > PERSIST_MAX_EQ_PRESET ||
        rec->output_route > PERSIST_MAX_OUTPUT_ROUTE ||
        rec->screen_timeout_mode > PERSIST_MAX_SCREEN_TIMEOUT_MODE ||
        rec->format_filter > PERSIST_MAX_FORMAT_FILTER ||
        rec->queue_format_filter > PERSIST_MAX_FORMAT_FILTER ||
        rec->tz_offset_min < PERSIST_MIN_TZ_MIN ||
        rec->tz_offset_min > PERSIST_MAX_TZ_MIN ||
        (rec->time_flags & ~PERSIST_TIME_FLAG_TZ_VALID) != 0U ||
        rec->alarm_enabled > 1U ||
        rec->alarm_hour > PERSIST_MAX_ALARM_HOUR ||
        rec->alarm_minute > PERSIST_MAX_ALARM_MINUTE ||
        rec->alarm_repeat > PERSIST_MAX_ALARM_REPEAT ||
        rec->alarm_source > PERSIST_MAX_ALARM_SOURCE ||
        rec->alarm_reserved != 0U ||
        !audio_tuning_valid(rec->custom_eq_bands, rec->stereo_balance) ||
        rec->fav_count > PERSIST_MAX_FAVORITES ||
        !valid_utf8_field(rec->last_title, sizeof rec->last_title) ||
        !valid_utf8_field(rec->last_artist, sizeof rec->last_artist)) {
        return false;
    }
    if (rec->alarm_volume == 0U) {
        if (rec->alarm_enabled != 0U) {
            return false;
        }
    } else if (rec->alarm_volume < PERSIST_MIN_ALARM_VOLUME ||
               rec->alarm_volume > PERSIST_MAX_VOLUME) {
        return false;
    }
    for (i = 0U; i < rec->fav_count; ++i) {
        if (rec->fav_hashes[i] == 0ULL) {
            return false;
        }
    }
    return persist_crc32((const uint8_t *)rec, offsetof(PersistRecord, crc32)) == rec->crc32;
}

static bool record_all_erased(const PersistRecord *rec)
{
    const uint32_t *words = (const uint32_t *)rec;
    size_t i;
    for (i = 0U; i < PERSIST_RECORD_WORDS; ++i) {
        if (words[i] != UINT32_MAX) {
            return false;
        }
    }
    return true;
}

static void unpack_record(const PersistRecord *rec, PersistState *state)
{
    size_t title_len = strlen(rec->last_title);
    size_t artist_len = strlen(rec->last_artist);
    uint16_t i;

    memset(state, 0, sizeof *state);
    state->volume = rec->volume;
    state->play_mode = rec->play_mode;
    state->queue_kind = rec->queue_kind;
    state->eq_preset = rec->eq_preset;
    state->output_route = rec->output_route;
    state->screen_timeout_mode = rec->screen_timeout_mode;
    state->format_filter = rec->format_filter;
    state->queue_format_filter = rec->queue_format_filter;
    memcpy(state->custom_eq_bands, rec->custom_eq_bands, sizeof state->custom_eq_bands);
    state->stereo_balance = rec->stereo_balance;
    state->fav_count = rec->fav_count;
    state->sequence = rec->sequence;
    state->last_track_hash = rec->last_track_hash;
    state->queue_hash = rec->queue_hash;
    state->last_position_ms = rec->last_position_ms;
    state->last_duration_ms = rec->last_duration_ms;
    memcpy(state->last_title, rec->last_title, title_len + 1U);
    memcpy(state->last_artist, rec->last_artist, artist_len + 1U);
    for (i = 0U; i < rec->fav_count; ++i) {
        state->fav_hashes[i] = rec->fav_hashes[i];
    }
    if ((rec->time_flags & PERSIST_TIME_FLAG_TZ_VALID) != 0U) {
        state->tz_offset_min = rec->tz_offset_min;
    } else {
        state->tz_offset_min = PERSIST_DEFAULT_TZ_MIN;
    }
    state->ntp_server_ip = rec->ntp_server_ip;
    if (rec->alarm_volume == 0U) {
        state->alarm_enabled = 0U;
        state->alarm_hour = PERSIST_DEFAULT_ALARM_HOUR;
        state->alarm_minute = PERSIST_DEFAULT_ALARM_MINUTE;
        state->alarm_repeat = PERSIST_DEFAULT_ALARM_REPEAT;
        state->alarm_source = PERSIST_DEFAULT_ALARM_SOURCE;
        state->alarm_volume = PERSIST_DEFAULT_ALARM_VOLUME;
        state->alarm_track_index = 0U;
    } else {
        state->alarm_enabled = rec->alarm_enabled;
        state->alarm_hour = rec->alarm_hour;
        state->alarm_minute = rec->alarm_minute;
        state->alarm_repeat = rec->alarm_repeat;
        state->alarm_source = rec->alarm_source;
        state->alarm_volume = rec->alarm_volume;
        state->alarm_track_index = rec->alarm_track_index;
    }
}

static void pack_record(const PersistState *state, uint32_t sequence, PersistRecord *rec)
{
    size_t title_len = strlen(state->last_title);
    size_t artist_len = strlen(state->last_artist);
    uint16_t i;

    memset(rec, 0, sizeof *rec);
    rec->magic = PERSIST_MAGIC;
    rec->version = PERSIST_VERSION;
    rec->volume = state->volume;
    rec->play_mode = state->play_mode;
    rec->sequence = sequence;
    rec->queue_kind = state->queue_kind;
    rec->eq_preset = state->eq_preset;
    rec->fav_count = state->fav_count;
    rec->last_track_hash = state->last_track_hash;
    rec->queue_hash = state->queue_hash;
    rec->last_position_ms = state->last_position_ms;
    rec->last_duration_ms = state->last_duration_ms;
    memcpy(rec->last_title, state->last_title, title_len + 1U);
    memcpy(rec->last_artist, state->last_artist, artist_len + 1U);
    for (i = 0U; i < state->fav_count; ++i) {
        rec->fav_hashes[i] = state->fav_hashes[i];
    }
    rec->output_route = state->output_route;
    rec->screen_timeout_mode = state->screen_timeout_mode;
    memcpy(rec->custom_eq_bands, state->custom_eq_bands, sizeof rec->custom_eq_bands);
    rec->stereo_balance = state->stereo_balance;
    rec->format_filter = state->format_filter;
    rec->queue_format_filter = state->queue_format_filter;
    rec->tz_offset_min = state->tz_offset_min;
    rec->ntp_server_ip = state->ntp_server_ip;
    rec->alarm_track_index = state->alarm_track_index;
    rec->time_flags = PERSIST_TIME_FLAG_TZ_VALID;
    rec->alarm_enabled = state->alarm_enabled;
    rec->alarm_hour = state->alarm_hour;
    rec->alarm_minute = state->alarm_minute;
    rec->alarm_repeat = state->alarm_repeat;
    rec->alarm_source = state->alarm_source;
    rec->alarm_volume = state->alarm_volume;
    rec->alarm_reserved = 0U;
    rec->crc32 = persist_crc32((const uint8_t *)rec, offsetof(PersistRecord, crc32));
}

void persist_defaults(PersistState *state)
{
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof *state);
    state->volume = PERSIST_DEFAULT_VOLUME;
    state->play_mode = 0U;
    state->queue_kind = (uint8_t)PERSIST_QUEUE_ALL;
    state->eq_preset = 0U;
    state->output_route = 0U;
    state->screen_timeout_mode = (uint8_t)PERSIST_SCREEN_TIMEOUT_60S;
    state->tz_offset_min = PERSIST_DEFAULT_TZ_MIN;
    state->ntp_server_ip = 0U;
    state->alarm_enabled = 0U;
    state->alarm_hour = PERSIST_DEFAULT_ALARM_HOUR;
    state->alarm_minute = PERSIST_DEFAULT_ALARM_MINUTE;
    state->alarm_repeat = PERSIST_DEFAULT_ALARM_REPEAT;
    state->alarm_source = PERSIST_DEFAULT_ALARM_SOURCE;
    state->alarm_volume = PERSIST_DEFAULT_ALARM_VOLUME;
    state->alarm_track_index = 0U;
}

bool persist_load(PersistState *state)
{
    uint32_t slot;
    bool found = false;

    if (state == NULL) {
        return false;
    }
    persist_defaults(state);

    for (slot = 0U; slot < PERSIST_BKPSRAM_SLOTS; ++slot) {
        if (display_bkpsram_read_words(slot * PERSIST_RECORD_BYTES,
                                       (uint32_t *)&scratch,
                                       PERSIST_RECORD_WORDS) &&
            record_valid(&scratch)) {
            if (!found || seq_newer(scratch.sequence, state->sequence)) {
                unpack_record(&scratch, state);
                found = true;
            }
        }
    }

    for (slot = 0U; slot < PERSIST_QSPI_SLOTS; ++slot) {
        uint32_t qspi_offset = DISPLAY_QSPI_JOURNAL_BASE + slot * PERSIST_RECORD_BYTES;
        if (display_qspi_read(qspi_offset, (uint8_t *)&scratch, PERSIST_RECORD_BYTES) &&
            record_valid(&scratch)) {
            if (!found || seq_newer(scratch.sequence, state->sequence)) {
                unpack_record(&scratch, state);
                found = true;
            }
        }
    }

    return found;
}

static bool plan_qspi_commit(bool *need_erase, uint32_t *erase_offset, uint32_t *write_offset)
{
    bool slot_erased[PERSIST_QSPI_SLOTS];
    bool has_valid = false;
    uint32_t best_slot = 0U;
    uint32_t best_seq = 0U;
    uint32_t slot;

    for (slot = 0U; slot < PERSIST_QSPI_SLOTS; ++slot) {
        uint32_t qspi_offset = DISPLAY_QSPI_JOURNAL_BASE + slot * PERSIST_RECORD_BYTES;
        if (!display_qspi_read(qspi_offset, (uint8_t *)&scratch, PERSIST_RECORD_BYTES)) {
            return false;
        }
        slot_erased[slot] = record_all_erased(&scratch);
        if (!slot_erased[slot] && record_valid(&scratch)) {
            if (!has_valid || seq_newer(scratch.sequence, best_seq)) {
                best_seq = scratch.sequence;
                best_slot = slot;
                has_valid = true;
            }
        }
    }

    if (!has_valid) {
        *need_erase = !(slot_erased[0] && slot_erased[1]);
        *erase_offset = DISPLAY_QSPI_JOURNAL_BASE;
        *write_offset = DISPLAY_QSPI_JOURNAL_BASE;
        return true;
    }

    {
        uint32_t active_sub = best_slot / 2U;
        uint32_t second_slot = active_sub * 2U + 1U;
        if (best_slot == active_sub * 2U && slot_erased[second_slot]) {
            *need_erase = false;
            *erase_offset = 0U;
            *write_offset = DISPLAY_QSPI_JOURNAL_BASE + second_slot * PERSIST_RECORD_BYTES;
        } else {
            uint32_t other_sub = active_sub ^ 1U;
            uint32_t sub_base = DISPLAY_QSPI_JOURNAL_BASE + other_sub * PERSIST_SUBSECTOR_BYTES;
            *need_erase = true;
            *erase_offset = sub_base;
            *write_offset = sub_base;
        }
    }
    return true;
}

bool persist_save(PersistState *state, bool flush_flash)
{
    bool qspi_ready_to_write = false;
    bool need_erase = false;
    uint32_t erase_offset = 0U;
    uint32_t write_offset = 0U;
    uint32_t next_seq;
    uint32_t bkp_slot;
    bool bkp_ok;
    bool qspi_ok = true;

    if (!state_valid(state)) {
        return false;
    }

    if (flush_flash) {
        qspi_ready_to_write = plan_qspi_commit(&need_erase, &erase_offset, &write_offset);
    }

    next_seq = state->sequence + 1U;
    pack_record(state, next_seq, &scratch);

    bkp_slot = (next_seq - 1U) & 1U;
    bkp_ok = display_bkpsram_write_words(bkp_slot * PERSIST_RECORD_BYTES,
                                         (const uint32_t *)&scratch,
                                         PERSIST_RECORD_WORDS);

    if (flush_flash) {
        if (!qspi_ready_to_write) {
            qspi_ok = false;
        } else if (need_erase && !display_qspi_erase_4k(erase_offset)) {
            qspi_ok = false;
        } else {
            qspi_ok = display_qspi_write(write_offset,
                                         (const uint8_t *)&scratch,
                                         PERSIST_RECORD_BYTES);
        }
    }

    if (bkp_ok || (flush_flash && qspi_ok)) {
        state->sequence = next_seq;
    }

    return bkp_ok && (!flush_flash || qspi_ok);
}

bool persist_is_favorite(const PersistState *state, uint64_t track_hash)
{
    uint16_t count;
    uint16_t i;
    if (state == NULL || track_hash == 0ULL) {
        return false;
    }
    count = state->fav_count <= PERSIST_MAX_FAVORITES ? state->fav_count : PERSIST_MAX_FAVORITES;
    for (i = 0U; i < count; ++i) {
        if (state->fav_hashes[i] == track_hash) {
            return true;
        }
    }
    return false;
}

bool persist_toggle_favorite(PersistState *state, uint64_t track_hash, bool *now_favorite)
{
    uint16_t write = 0U;
    uint16_t i;
    bool found = false;

    if (now_favorite != NULL) {
        *now_favorite = false;
    }
    if (state == NULL || track_hash == 0ULL || state->fav_count > PERSIST_MAX_FAVORITES) {
        return false;
    }

    for (i = 0U; i < state->fav_count; ++i) {
        if (state->fav_hashes[i] == track_hash) {
            found = true;
        } else {
            state->fav_hashes[write++] = state->fav_hashes[i];
        }
    }

    if (found) {
        for (i = write; i < state->fav_count; ++i) {
            state->fav_hashes[i] = 0ULL;
        }
        state->fav_count = write;
        return true;
    }

    if (state->fav_count >= PERSIST_MAX_FAVORITES) {
        return false;
    }
    state->fav_hashes[state->fav_count++] = track_hash;
    if (now_favorite != NULL) {
        *now_favorite = true;
    }
    return true;
}
