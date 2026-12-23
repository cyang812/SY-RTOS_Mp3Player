#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CONSOLE_FAULT_NONE,
    CONSOLE_FAULT_INIT,
    CONSOLE_FAULT_NOT_READY,
    CONSOLE_FAULT_ARGUMENT,
    CONSOLE_FAULT_CONTEXT,
    CONSOLE_FAULT_TRANSMIT,
    CONSOLE_FAULT_OS
} ConsoleFault;

typedef struct {
    bool ready;
    ConsoleFault fault;
    uint32_t failures;
    uint32_t hal_status;
    uint32_t hal_error;
    uint32_t requested_bytes;
    uint32_t remaining_bytes;
    uint32_t elapsed_ms;
    uint32_t status_flags;
    uint32_t max_write_ms;
    uint32_t os_error;
    uint32_t rx_bytes;
    uint32_t rx_overflows;
    uint32_t rx_errors;
} ConsoleDiagnostics;

#define CONSOLE_MIRROR_CAPACITY 4096U

bool console_init(void);
bool console_enable_task_tx(void);
void console_enter_emergency(void);
/* Nonempty writes require thread mode with every interrupt mask clear. */
bool console_write(const unsigned char *bytes, size_t count);
uint32_t console_mirror_head_seq(void);
size_t console_mirror_read(uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out);
void console_mirror_reset(void);
bool console_read_byte(uint8_t *byte);
bool console_wait_rx(uint32_t timeout_ms);
void console_signal_external_rx_from_isr(void);
void console_get_diagnostics(ConsoleDiagnostics *snapshot);
void console_uart_irq(void);

#endif
