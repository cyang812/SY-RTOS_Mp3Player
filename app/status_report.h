#ifndef STATUS_REPORT_H
#define STATUS_REPORT_H

#include <stddef.h>
#include <stdint.h>
#include "console.h"
#include "player.h"

int status_format(char *buffer, size_t capacity, const PlayerDiagnostics *player,
                  const ConsoleDiagnostics *console, uint32_t core_clock_hz);
int status_format_stacks(char *buffer, size_t capacity);
void status_report_task(void *argument);

#endif
