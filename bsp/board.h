#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BOARD_DMA_REGION_BASE 0x2004C000UL
#define BOARD_DMA_REGION_SIZE 0x00004000UL

bool board_init(void);
bool board_dma_buffer_coherent(const void *buffer, size_t size);
bool board_msp_stack_usage(uint32_t *used_bytes, uint32_t *total_bytes);
#ifdef TEST_BOARD
void board_test_configure_msp(uint32_t *words, size_t word_count, size_t active_top_bytes);
#endif
void board_led_toggle(void);
void board_led_set(bool on);
bool board_user_button_pressed(void);
#if defined(__ICCARM__)
#define BOARD_NORETURN __noreturn
#elif defined(_MSC_VER)
#define BOARD_NORETURN __declspec(noreturn)
#else
#define BOARD_NORETURN _Noreturn
#endif
BOARD_NORETURN void board_fail_stop(uint32_t error_code);

#endif
