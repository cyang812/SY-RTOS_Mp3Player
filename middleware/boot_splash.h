#ifndef BOOT_SPLASH_H
#define BOOT_SPLASH_H

#include <stdbool.h>
#include <stdint.h>

#define BOOT_SPLASH_COVER_SIZE 104U
#define BOOT_SPLASH_VINYL_SIZE 88U

void boot_splash_render_vinyl(uint16_t *pixels, uint32_t size,
                              uint32_t angle_deg, bool card_frame);
void boot_splash_render_screen(uint16_t *framebuffer, uint32_t width, uint32_t height);

#endif
