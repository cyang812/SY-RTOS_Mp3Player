#ifndef MP3_FIXTURE_H
#define MP3_FIXTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

size_t mp3_fixture(uint8_t *frame, size_t capacity, uint32_t rate,
                   unsigned int channels, unsigned int kbps,
                   bool signal, unsigned int main_data_begin);

#endif
