#ifndef PERSIST_STORE_H
#define PERSIST_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PERSIST_MAGIC UINT32_C(0x53505953)
#define PERSIST_VERSION 1U
#define PERSIST_RECORD_BYTES 2048U
#define PERSIST_MAX_FAVORITES 208U
#define PERSIST_EQ_BANDS 5U
#define PERSIST_MAX_FORMAT_FILTER 6U
#define PERSIST_DEFAULT_TZ_MIN 480
#define PERSIST_MIN_TZ_MIN (-720)
#define PERSIST_MAX_TZ_MIN 840
#define PERSIST_TIME_FLAG_TZ_VALID 0x01U
#define PERSIST_DEFAULT_ALARM_HOUR 7U
#define PERSIST_DEFAULT_ALARM_MINUTE 30U
#define PERSIST_DEFAULT_ALARM_VOLUME 55U
#define PERSIST_MIN_ALARM_VOLUME 10U

typedef enum {
    PERSIST_QUEUE_ALL = 0,
    PERSIST_QUEUE_FOLDER = 1,
    PERSIST_QUEUE_PLAYLIST = 2,
    PERSIST_QUEUE_FAVORITES = 3,
    PERSIST_QUEUE_FORMAT = 4
} PersistQueueKind;

typedef enum {
    PERSIST_SCREEN_TIMEOUT_60S = 0,
    PERSIST_SCREEN_TIMEOUT_30S = 1,
    PERSIST_SCREEN_TIMEOUT_OFF = 2,
    PERSIST_SCREEN_TIMEOUT_AMBIENT = 3
} PersistScreenTimeout;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t volume;
    uint8_t play_mode;
    uint32_t sequence;
    uint8_t queue_kind;
    uint8_t eq_preset;
    uint16_t fav_count;
    uint64_t last_track_hash;
    uint64_t queue_hash;
    uint32_t last_position_ms;
    uint32_t last_duration_ms;
    char last_title[128];
    char last_artist[128];
    uint64_t fav_hashes[PERSIST_MAX_FAVORITES];
    uint8_t output_route;
    uint8_t screen_timeout_mode;
    int8_t custom_eq_bands[PERSIST_EQ_BANDS];
    int8_t stereo_balance;
    uint8_t format_filter;
    uint8_t queue_format_filter;
    int16_t tz_offset_min;
    uint32_t ntp_server_ip;
    uint16_t alarm_track_index;
    uint8_t time_flags;
    uint8_t alarm_enabled;
    uint8_t alarm_hour;
    uint8_t alarm_minute;
    uint8_t alarm_repeat;
    uint8_t alarm_source;
    uint8_t alarm_volume;
    uint8_t alarm_reserved;
    uint8_t reserved1[58];
    uint32_t crc32;
} PersistRecord;

typedef struct {
    uint8_t volume;
    uint8_t play_mode;
    uint8_t queue_kind;
    uint8_t eq_preset;
    uint8_t output_route;
    uint8_t screen_timeout_mode;
    uint8_t format_filter;
    uint8_t queue_format_filter;
    int8_t custom_eq_bands[PERSIST_EQ_BANDS];
    int8_t stereo_balance;
    uint16_t fav_count;
    uint32_t sequence;
    uint64_t last_track_hash;
    uint64_t queue_hash;
    uint32_t last_position_ms;
    uint32_t last_duration_ms;
    char last_title[128];
    char last_artist[128];
    uint64_t fav_hashes[PERSIST_MAX_FAVORITES];
    int16_t tz_offset_min;
    uint32_t ntp_server_ip;
    uint16_t alarm_track_index;
    uint8_t alarm_enabled;
    uint8_t alarm_hour;
    uint8_t alarm_minute;
    uint8_t alarm_repeat;
    uint8_t alarm_source;
    uint8_t alarm_volume;
} PersistState;

void persist_defaults(PersistState *state);
bool persist_load(PersistState *state);
bool persist_save(PersistState *state, bool flush_flash);
bool persist_is_favorite(const PersistState *state, uint64_t track_hash);
bool persist_toggle_favorite(PersistState *state, uint64_t track_hash, bool *now_favorite);

#endif
