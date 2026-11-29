#ifndef UI_ARTWORK_H
#define UI_ARTWORK_H

#include <stdbool.h>
#include "lvgl.h"
#include "track_metadata.h"

typedef bool (*UiArtworkYield)(void *context);

lv_draw_buf_t *ui_artwork_decode(const TrackMetadata *metadata, uint32_t *error,
                                 UiArtworkYield yield, void *context);

#endif
