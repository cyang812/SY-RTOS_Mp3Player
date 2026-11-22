#ifndef UI_ARTWORK_H
#define UI_ARTWORK_H

#include "lvgl.h"
#include "track_metadata.h"

lv_draw_buf_t *ui_artwork_decode(const TrackMetadata *metadata, uint32_t *error);

#endif
