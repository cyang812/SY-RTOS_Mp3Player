#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "audio_dma_state.h"

int main(void)
{
    AudioDmaState state = {0};
    AudioDmaSnapshot snapshot = {1, 500, 1, 0, 0};
    uint8_t half = 255;

    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_WRITABLE);
    assert(half == 0);
    audio_dma_commit(&state, 1);
    half = 255;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_NO_RELEASE);
    assert(half == 255);
    snapshot.sequence = 3;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_MISSED);

    state.last_committed = 0;
    snapshot.sequence = 1;
    snapshot.active_half = 0;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_MISSED);
    snapshot.active_half = 1;
    snapshot.remaining_frames = 100;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_MISSED);
    snapshot.remaining_frames = 101;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_WRITABLE);
    snapshot.error_flags = 1;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_ERROR);

    state.last_committed = UINT32_MAX;
    snapshot.sequence = 0;
    snapshot.active_half = 0;
    snapshot.remaining_frames = 500;
    snapshot.error_flags = 0;
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_WRITABLE);
    assert(half == 1);
    audio_dma_commit(&state, 0);
    assert(audio_dma_claim(&state, &snapshot, 100, &half) == AUDIO_DMA_NO_RELEASE);
    puts("PASS: DMA generations, ownership, exact copy guard, faults, rollover");
    return 0;
}
