#ifndef UART_CMD_H
#define UART_CMD_H

#include <stdbool.h>

void uart_cmd_reset(void);
void uart_cmd_process_line(const char *line);
bool uart_cmd_poll(void);

#endif
