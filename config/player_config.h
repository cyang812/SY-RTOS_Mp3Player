#ifndef PLAYER_CONFIG_H
#define PLAYER_CONFIG_H

#define PLAYER_DEFAULT_FILE       "demo.mp3"
#define PLAYER_RING_CAPACITY      32768U
#define PLAYER_PREFILL_BYTES      8192U
#define PLAYER_INPUT_CAPACITY     4096U
#define PLAYER_STORAGE_CHUNK      2048U
#define PLAYER_PCM_FRAMES         1152U
#define PLAYER_PCM_CHANNELS       2U
#define PLAYER_RESYNC_LIMIT       4096U
#define PLAYER_PATH_CAPACITY      1024U

#if PLAYER_PREFILL_BYTES > PLAYER_RING_CAPACITY || PLAYER_PREFILL_BYTES == 0
#error "The startup prefill must fit the compressed ring."
#endif
#if PLAYER_PCM_FRAMES != 1152U || PLAYER_PCM_CHANNELS != 2U
#error "The current MPEG-1 packetizer produces 1152-frame stereo blocks."
#endif
#if PLAYER_INPUT_CAPACITY < 1440U || PLAYER_STORAGE_CHUNK == 0
#error "The decoder window and storage chunk must hold valid input."
#endif

#endif
