#ifndef AUDIO_DMA_STATE_H
#define AUDIO_DMA_STATE_H

#include <stdint.h>

typedef struct {
    volatile uint32_t last_committed;
} AudioDmaState;

typedef struct {
    uint32_t sequence;
    uint32_t remaining_frames;
    uint8_t active_half;
    uint32_t error_flags;
    uint32_t release_cycles;
} AudioDmaSnapshot;

typedef enum {
    AUDIO_DMA_NO_RELEASE,
    AUDIO_DMA_WRITABLE,
    AUDIO_DMA_MISSED,
    AUDIO_DMA_ERROR
} AudioDmaDecision;

AudioDmaDecision audio_dma_claim(AudioDmaState *state,
    const AudioDmaSnapshot *snapshot, uint32_t guard_frames, uint8_t *half);
/* Commit only after the guarded copy, serialized against the DMA IRQ. */
void audio_dma_commit(AudioDmaState *state, uint32_t sequence);

#endif
