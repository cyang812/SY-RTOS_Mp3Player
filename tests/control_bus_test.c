#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "os.h"
#include "control_bus.h"
#include "stm32f7xx_hal.h"

TestCoreControl test_core;
I2C_TypeDef test_control_i2c;
uint32_t test_primask, test_ipsr, test_basepri, test_faultmask;
static bool locked;
static HAL_StatusTypeDef transfer_result = HAL_OK;
static uint32_t transfers;
static bool audio_preemption;
static bool stuck_transfer;
static bool boot_transfer = true;
static bool early_completion;
static bool transfer_timeout;
static bool abort_timeout;
static bool interrupt_error;
static bool pending_transfer;
static bool pending_abort;
static bool pending_write;
static bool event_irq_enabled, error_irq_enabled;
static uint32_t resets;
static I2C_HandleTypeDef *active_bus;
static uint8_t *pending_data;
static uint16_t pending_count;

void control_bus_event_irq(void);
void control_bus_error_irq(void);

OsResult os_mutex_init(OsMutex *mutex, OsMutexType type)
{
    assert(type == OS_MUTEX_NORMAL);
    memset(mutex, 0, sizeof *mutex);
    return OS_SUCCESS;
}

OsResult os_mutex_lock(OsMutex *mutex, uint32_t timeout)
{
    (void)mutex;
    assert(!locked && timeout == 5U);
    locked = true;
    return OS_SUCCESS;
}

OsResult os_mutex_unlock(OsMutex *mutex)
{
    (void)mutex;
    assert(locked);
    locked = false;
    return OS_SUCCESS;
}

OsResult os_event_init(OsEventFlags *events, uint32_t initial)
{
    memset(events, 0, sizeof *events);
    events->bits = initial;
    return OS_SUCCESS;
}

OsResult os_event_clear(OsEventFlags *events, uint32_t bits)
{
    assert(locked && test_ipsr == 0 && bits != 0U);
    events->bits &= ~bits;
    return OS_SUCCESS;
}

OsResult os_event_set_from_isr(OsEventFlags *events, uint32_t bits)
{
    assert(locked && test_ipsr != 0U && bits != 0U);
    events->bits |= bits;
    return OS_SUCCESS;
}

OsResult os_event_wait(OsEventFlags *events, uint32_t bits, OsEventMode mode,
                       bool clear, uint32_t timeout, uint32_t *matched)
{
    assert(locked && test_ipsr == 0U && test_primask == 0U);
    assert(mode == OS_EVENT_ANY && clear && timeout == 5U);
    if ((events->bits & bits) == 0U &&
        ((pending_abort && !abort_timeout) || (pending_transfer && !transfer_timeout))) {
        test_ipsr = (uint32_t)(interrupt_error && !pending_abort ? I2C3_ER_IRQn : I2C3_EV_IRQn) + 16U;
        if (interrupt_error && !pending_abort) control_bus_error_irq();
        else control_bus_event_irq();
        test_ipsr = 0;
    }
    *matched = events->bits & bits;
    if (*matched == 0U) {
        return OS_TIMEOUT;
    }
    events->bits &= ~*matched;
    return OS_SUCCESS;
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    assert((irq == I2C3_EV_IRQn || irq == I2C3_ER_IRQn) && priority == 6U && subpriority == 0U);
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq)
{
    assert(irq == I2C3_EV_IRQn || irq == I2C3_ER_IRQn);
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    assert(irq == I2C3_EV_IRQn || irq == I2C3_ER_IRQn);
    if (irq == I2C3_EV_IRQn) event_irq_enabled = true;
    else error_irq_enabled = true;
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    assert(irq == I2C3_EV_IRQn || irq == I2C3_ER_IRQn);
    if (irq == I2C3_EV_IRQn) event_irq_enabled = false;
    else error_irq_enabled = false;
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clock)
{
    assert(clock->PeriphClockSelection == RCC_PERIPHCLK_I2C3);
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *pins)
{
    assert(port == GPIOH && pins->Pin == (GPIO_PIN_7 | GPIO_PIN_8));
    assert(pins->Alternate == GPIO_AF4_I2C3 && pins->Mode == GPIO_MODE_AF_OD);
}

HAL_StatusTypeDef HAL_I2C_Init(I2C_HandleTypeDef *bus)
{
    assert(bus->Instance == I2C3);
    bus->State = HAL_I2C_STATE_READY;
    bus->Mode = HAL_I2C_MODE_NONE;
    bus->ErrorCode = 0;
    bus->Instance->CR1 = I2C_CR1_PE;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_DeInit(I2C_HandleTypeDef *bus)
{
    assert(!event_irq_enabled && !error_irq_enabled);
    bus->Instance->CR1 = 0;
    bus->State = HAL_I2C_STATE_RESET;
    bus->Mode = HAL_I2C_MODE_NONE;
    return HAL_OK;
}

void test_control_bus_reset(void)
{
    memset(&test_control_i2c, 0, sizeof test_control_i2c);
    pending_transfer = false;
    pending_abort = false;
    stuck_transfer = false;
    resets++;
}

HAL_I2C_StateTypeDef HAL_I2C_GetState(const I2C_HandleTypeDef *bus)
{
    return bus->State;
}

HAL_StatusTypeDef HAL_I2CEx_ConfigAnalogFilter(I2C_HandleTypeDef *bus, uint32_t filter)
{
    (void)bus;
    assert(filter == I2C_ANALOGFILTER_ENABLE);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Mem_Read(I2C_HandleTypeDef *bus, uint16_t address,
                                 uint16_t reg, uint16_t width, uint8_t *data,
                                 uint16_t count, uint32_t timeout)
{
    assert((locked || boot_transfer) && test_primask == 0 && test_ipsr == 0 && test_basepri == 0 && test_faultmask == 0);
    assert(address == 0x70 && reg == 2 && width == I2C_MEMADD_SIZE_8BIT && count == 2 && timeout == 5);
    data[0] = 17; data[1] = 34;
    bus->ErrorCode = transfer_result == HAL_OK ? 0U : 5U;
    transfers++;
    if (stuck_transfer || (audio_preemption && timeout < 11U)) {
        stuck_transfer = true;
        bus->ErrorCode = HAL_I2C_ERROR_TIMEOUT;
        return HAL_ERROR;
    }
    return transfer_result;
}

uint32_t HAL_I2C_GetError(const I2C_HandleTypeDef *bus)
{
    return bus->ErrorCode;
}

HAL_StatusTypeDef HAL_I2C_Mem_Write(I2C_HandleTypeDef *bus, uint16_t address,
                                  uint16_t reg, uint16_t width, uint8_t *data,
                                  uint16_t count, uint32_t timeout)
{
    assert(locked && address == 0x34U && reg == 0x420U &&
           width == I2C_MEMADD_SIZE_16BIT && count == 2U && timeout == 5U);
    assert(data[0] == 2U && data[1] == 0U);
    bus->ErrorCode = stuck_transfer ? HAL_I2C_ERROR_TIMEOUT : 0U;
    return stuck_transfer ? HAL_ERROR : HAL_OK;
}

void HAL_I2C_EV_IRQHandler(I2C_HandleTypeDef *bus)
{
    assert(event_irq_enabled && bus == active_bus);
    if (pending_abort && !abort_timeout) {
        pending_abort = false;
        pending_transfer = false;
        stuck_transfer = false;
        bus->Instance->ISR = 0;
        bus->State = HAL_I2C_STATE_READY;
        bus->Mode = HAL_I2C_MODE_NONE;
        HAL_I2C_AbortCpltCallback(bus);
    } else if (pending_transfer && !transfer_timeout) {
        pending_transfer = false;
        bus->Instance->ISR = 0;
        bus->State = HAL_I2C_STATE_READY;
        bus->Mode = HAL_I2C_MODE_NONE;
        if (pending_write) {
            assert(pending_count == 2U && pending_data[0] == 2U && pending_data[1] == 0U);
            HAL_I2C_MemTxCpltCallback(bus);
        } else {
            pending_data[0] = 17;
            pending_data[1] = 34;
            HAL_I2C_MemRxCpltCallback(bus);
        }
    }
}

void HAL_I2C_ER_IRQHandler(I2C_HandleTypeDef *bus)
{
    assert(error_irq_enabled && bus == active_bus);
    pending_transfer = false;
    bus->Instance->ISR = 0;
    bus->State = HAL_I2C_STATE_READY;
    bus->Mode = HAL_I2C_MODE_NONE;
    bus->ErrorCode = HAL_I2C_ERROR_AF;
    HAL_I2C_ErrorCallback(bus);
}

static HAL_StatusTypeDef start_interrupt_transfer(I2C_HandleTypeDef *bus,
                                                 uint8_t *data, uint16_t count, bool write)
{
    assert(!boot_transfer && locked && event_irq_enabled && error_irq_enabled);
    active_bus = bus;
    transfers++;
    if (transfer_result != HAL_OK) {
        bus->ErrorCode = 5;
        return transfer_result;
    }
    if (stuck_transfer) return HAL_BUSY;
    pending_data = data;
    pending_count = count;
    pending_write = write;
    pending_transfer = true;
    bus->ErrorCode = 0;
    bus->State = write ? HAL_I2C_STATE_BUSY_TX : HAL_I2C_STATE_BUSY_RX;
    bus->Mode = HAL_I2C_MODE_MEM;
    bus->Instance->ISR = I2C_ISR_BUSY;
    if (early_completion) {
        test_ipsr = (uint32_t)I2C3_EV_IRQn + 16U;
        control_bus_event_irq();
        test_ipsr = 0;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_I2C_Mem_Read_IT(I2C_HandleTypeDef *bus, uint16_t address,
                                    uint16_t reg, uint16_t width, uint8_t *data, uint16_t count)
{
    assert(address == 0x70U && reg == 2U && width == I2C_MEMADD_SIZE_8BIT && count == 2U);
    return start_interrupt_transfer(bus, data, count, false);
}

HAL_StatusTypeDef HAL_I2C_Mem_Write_IT(I2C_HandleTypeDef *bus, uint16_t address,
                                     uint16_t reg, uint16_t width, uint8_t *data, uint16_t count)
{
    assert(address == 0x34U && reg == 0x420U && width == I2C_MEMADD_SIZE_16BIT && count == 2U);
    return start_interrupt_transfer(bus, data, count, true);
}

HAL_StatusTypeDef HAL_I2C_Master_Abort_IT(I2C_HandleTypeDef *bus, uint16_t address)
{
    assert(!event_irq_enabled && !error_irq_enabled && address == 0x70U);
    assert(bus->Mode == HAL_I2C_MODE_MEM && bus->State == HAL_I2C_STATE_BUSY_RX);
    bus->State = HAL_I2C_STATE_ABORT;
    pending_abort = true;
    return HAL_OK;
}

int main(void)
{
    uint8_t data[2];
    ControlBusDiagnostics diagnostics;
    assert(control_bus_init());
    assert(control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2) && !locked);
    assert(control_bus_enable_task_locking());
    boot_transfer = false;
    assert(control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2));
    assert(data[0] == 17 && data[1] == 34 && !locked);
    test_ipsr = 16;
    assert(!control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2));
    test_ipsr = 0; test_primask = 1;
    assert(!control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2) && test_primask == 1);
    test_primask = 0; test_basepri = 16;
    assert(!control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2));
    test_basepri = 0; test_faultmask = 1;
    assert(!control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2));
    test_faultmask = 0;
    assert(transfers == 2);
    transfer_result = HAL_TIMEOUT;
    assert(!control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2) && !locked);
    control_bus_get_diagnostics(&diagnostics);
    assert(diagnostics.fault == CONTROL_BUS_IO && diagnostics.hal_status == HAL_TIMEOUT);
    assert(diagnostics.hal_error == 5 && diagnostics.failures == 5);
    transfer_result = HAL_OK;
    assert(control_bus_read(0x70, 2, CONTROL_BUS_REG8, data, 2));
    control_bus_get_diagnostics(&diagnostics);
    assert(diagnostics.failures == 5 && diagnostics.hal_status == HAL_TIMEOUT);
    audio_preemption = true;
    {
        uint8_t mute[] = {2, 0};
        assert(control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data));
        assert(data[0] == 17U && data[1] == 34U);
        assert(control_bus_write(0x34U, 0x420U, CONTROL_BUS_REG16, mute, sizeof mute));
        assert(!locked);
    }
    early_completion = true;
    assert(control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data));
    early_completion = false;
    transfer_timeout = true;
    assert(!control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data) && !locked);
    control_bus_get_diagnostics(&diagnostics);
    assert(diagnostics.hal_status == HAL_TIMEOUT && diagnostics.hal_error == HAL_I2C_ERROR_TIMEOUT);
    assert(!pending_transfer && !pending_abort && !stuck_transfer);
    transfer_timeout = false;
    assert(control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data));

    transfer_timeout = true;
    abort_timeout = true;
    assert(!control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data) && !locked);
    assert(resets == 1U && !pending_transfer && !pending_abort);
    data[0] = 0xA5; data[1] = 0x5A;
    test_ipsr = (uint32_t)I2C3_EV_IRQn + 16U;
    control_bus_event_irq();
    test_ipsr = 0;
    assert(data[0] == 0xA5 && data[1] == 0x5A);
    transfer_timeout = false;
    abort_timeout = false;
    assert(control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data));
    assert(data[0] == 17U && data[1] == 34U);
    interrupt_error = true;
    assert(!control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data) && !locked);
    control_bus_get_diagnostics(&diagnostics);
    assert(diagnostics.hal_status == HAL_ERROR && diagnostics.hal_error == HAL_I2C_ERROR_AF);
    interrupt_error = false;
    assert(control_bus_read(0x70U, 2U, CONTROL_BUS_REG8, data, sizeof data));
    puts("PASS: shared I2C serialization, context guards, bounded timeout and retained faults");
    puts("PASS: preemption-safe interrupt transfers, early completion, abort and late-write prevention");
    return 0;
}
