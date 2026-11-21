#include "audio_dma_state.h"
#include <assert.h>
#include <stddef.h>

AudioDmaDecision audio_dma_claim(AudioDmaState *state,
    const AudioDmaSnapshot *snapshot, uint32_t guard_frames, uint8_t *half)
{
    uint32_t delta;
    uint8_t released;
    assert(state != NULL && snapshot != NULL && half != NULL);
    if (snapshot->error_flags != 0 || snapshot->active_half > 1) {
        return AUDIO_DMA_ERROR;
    }
    delta = snapshot->sequence - state->last_committed;
    if (delta == 0) {
        return AUDIO_DMA_NO_RELEASE;
    }
    released = (uint8_t)((snapshot->sequence - 1U) & 1U);
    if (delta != 1 || snapshot->active_half == released ||
        snapshot->remaining_frames <= guard_frames) {
        return AUDIO_DMA_MISSED;
    }
    *half = released;
    return AUDIO_DMA_WRITABLE;
}

void audio_dma_commit(AudioDmaState *state, uint32_t sequence)
{
    assert(state != NULL && sequence - state->last_committed == 1U);
    state->last_committed = sequence;
}
