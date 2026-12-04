#ifndef ALAC_DECODE_H
#define ALAC_DECODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t frame_length;
    uint32_t sample_rate;
    uint32_t avg_bit_rate;
    uint8_t bit_depth;
    uint8_t pb;
    uint8_t mb;
    uint8_t kb;
    uint8_t channels;
} AlacConfig;

bool alac_parse_config(const uint8_t *cookie, size_t size, AlacConfig *out);
bool alac_decode_packet(const AlacConfig *cfg,
                        const uint8_t *packet,
                        size_t packet_size,
                        int32_t *ch0,
                        int32_t *ch1,
                        uint16_t *extra0,
                        uint16_t *extra1,
                        size_t max_frames,
                        size_t *out_frames,
                        uint8_t *out_channels);

#endif
