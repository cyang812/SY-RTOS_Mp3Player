#ifndef BOARD_H
#define BOARD_H

#include <stdbool.h>
#include <stdint.h>

bool board_init(void);
void board_led_toggle(void);
void board_led_set(bool on);
#if defined(__ICCARM__)
#define BOARD_NORETURN __noreturn
#elif defined(_MSC_VER)
#define BOARD_NORETURN __declspec(noreturn)
#else
#define BOARD_NORETURN _Noreturn
#endif
BOARD_NORETURN void board_fail_stop(uint32_t error_code);

#endif
