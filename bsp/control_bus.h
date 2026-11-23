#ifndef CONTROL_BUS_H
#define CONTROL_BUS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    CONTROL_BUS_REG8,
    CONTROL_BUS_REG16
} ControlBusRegister;

typedef enum {
    CONTROL_BUS_NONE,
    CONTROL_BUS_ARGUMENT,
    CONTROL_BUS_CONTEXT,
    CONTROL_BUS_NOT_READY,
    CONTROL_BUS_OS,
    CONTROL_BUS_IO
} ControlBusFault;

typedef struct {
    ControlBusFault fault;
    uint32_t failures;
    uint32_t hal_status;
    uint32_t hal_error;
    uint32_t os_error;
    uint32_t status_flags;
    uint32_t abort_status;
    uint32_t recoveries;
    uint32_t recovery_status;
} ControlBusDiagnostics;

bool control_bus_init(void);
bool control_bus_enable_task_locking(void);
bool control_bus_read(uint16_t address, uint16_t reg, ControlBusRegister width, uint8_t *data, uint16_t count);
bool control_bus_write(uint16_t address, uint16_t reg, ControlBusRegister width, uint8_t *data, uint16_t count);
void control_bus_get_diagnostics(ControlBusDiagnostics *snapshot);
void control_bus_event_irq(void);
void control_bus_error_irq(void);

#endif
