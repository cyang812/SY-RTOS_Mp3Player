#include "control_bus.h"
#include <assert.h>
#include "os.h"
#include "stm32f7xx_hal.h"

static I2C_HandleTypeDef bus;
static OsMutex mutex;
static OsEventFlags completion;
static bool ready;
static bool task_locking;
static volatile ControlBusDiagnostics diagnostics;

#define BUS_TIMEOUT_MS 5U
#define EVENT_COMPLETE 1U
#define EVENT_ABORTED 2U

typedef enum { TRANSFER_IDLE, TRANSFER_IO, TRANSFER_ABORT } TransferPhase;
static volatile TransferPhase phase;
static volatile HAL_StatusTypeDef completion_status;
static volatile uint32_t completion_error;
static volatile OsResult notification_error;

static void bus_interrupts(bool enable)
{
    if (enable) {
        HAL_NVIC_EnableIRQ(I2C3_EV_IRQn);
        HAL_NVIC_EnableIRQ(I2C3_ER_IRQn);
    } else {
        HAL_NVIC_DisableIRQ(I2C3_EV_IRQn);
        HAL_NVIC_DisableIRQ(I2C3_ER_IRQn);
    }
}

static bool failure(ControlBusFault fault, uint32_t status, uint32_t error)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    diagnostics.fault = fault;
    diagnostics.failures++;
    if (fault == CONTROL_BUS_OS) {
        diagnostics.os_error = status;
    } else if (fault == CONTROL_BUS_IO) {
        diagnostics.hal_status = status;
        diagnostics.hal_error = error;
        diagnostics.status_flags = bus.Instance != NULL ? bus.Instance->ISR : 0U;
    }
    __set_PRIMASK(mask);
    return false;
}

static bool valid_context(void)
{
    return (__get_IPSR() == 0 && __get_PRIMASK() == 0 &&
            __get_BASEPRI() == 0 && __get_FAULTMASK() == 0) ||
           failure(CONTROL_BUS_CONTEXT, 0, 0);
}

bool control_bus_init(void)
{
    RCC_PeriphCLKInitTypeDef clocks = {0};
    GPIO_InitTypeDef pins = {0};
    HAL_StatusTypeDef status;
    if (!valid_context()) {
        return false;
    }
    if (ready) {
        return true;
    }
    clocks.PeriphClockSelection = RCC_PERIPHCLK_I2C3;
    clocks.I2c3ClockSelection = RCC_I2C3CLKSOURCE_PCLK1;
    status = HAL_RCCEx_PeriphCLKConfig(&clocks);
    if (status != HAL_OK) {
        return failure(CONTROL_BUS_IO, (uint32_t)status, 0);
    }
    __HAL_RCC_GPIOH_CLK_ENABLE();
    __HAL_RCC_I2C3_CLK_ENABLE();
    pins.Pin = GPIO_PIN_7 | GPIO_PIN_8;
    pins.Mode = GPIO_MODE_AF_OD;
    pins.Pull = GPIO_PULLUP;
    pins.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    pins.Alternate = GPIO_AF4_I2C3;
    HAL_GPIO_Init(GPIOH, &pins);
    bus.Instance = I2C3;
    bus.Init.Timing = 0x40912732U;
    bus.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
    bus.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
    bus.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
    bus.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
    status = HAL_I2C_Init(&bus);
    if (status == HAL_OK) {
        status = HAL_I2CEx_ConfigAnalogFilter(&bus, I2C_ANALOGFILTER_ENABLE);
    }
    if (status != HAL_OK) {
        return failure(CONTROL_BUS_IO, (uint32_t)status, HAL_I2C_GetError(&bus));
    }
    ready = true;
    if (task_locking) {
        bus_interrupts(true);
    }
    return true;
}

bool control_bus_enable_task_locking(void)
{
    OsResult result;
    if (!ready) {
        return failure(CONTROL_BUS_NOT_READY, 0, 0);
    }
    if (task_locking) {
        return true;
    }
    result = os_mutex_init(&mutex, OS_MUTEX_NORMAL);
    if (result == OS_SUCCESS) {
        result = os_event_init(&completion, 0U);
    }
    if (result != OS_SUCCESS) {
        return failure(CONTROL_BUS_OS, (uint32_t)result, 0);
    }
    task_locking = true;
    HAL_NVIC_SetPriority(I2C3_EV_IRQn, 6U, 0U);
    HAL_NVIC_SetPriority(I2C3_ER_IRQn, 6U, 0U);
    HAL_NVIC_ClearPendingIRQ(I2C3_EV_IRQn);
    HAL_NVIC_ClearPendingIRQ(I2C3_ER_IRQn);
    bus_interrupts(true);
    return true;
}

static void completed_from_isr(I2C_HandleTypeDef *handle, uint32_t event,
                               HAL_StatusTypeDef status)
{
    OsResult result;
    if (handle != &bus ||
        (event == EVENT_COMPLETE && phase != TRANSFER_IO) ||
        (event == EVENT_ABORTED && phase != TRANSFER_ABORT)) {
        return;
    }
    completion_status = status;
    completion_error = HAL_I2C_GetError(&bus);
    phase = TRANSFER_IDLE;
    result = os_event_set_from_isr(&completion, event);
    if (result != OS_SUCCESS) {
        notification_error = result;
    }
}

void HAL_I2C_MemRxCpltCallback(I2C_HandleTypeDef *handle)
{
    completed_from_isr(handle, EVENT_COMPLETE, HAL_OK);
}

void HAL_I2C_MemTxCpltCallback(I2C_HandleTypeDef *handle)
{
    completed_from_isr(handle, EVENT_COMPLETE, HAL_OK);
}

void HAL_I2C_ErrorCallback(I2C_HandleTypeDef *handle)
{
    completed_from_isr(handle, EVENT_COMPLETE, HAL_ERROR);
}

void HAL_I2C_AbortCpltCallback(I2C_HandleTypeDef *handle)
{
    completed_from_isr(handle, EVENT_ABORTED, HAL_OK);
}

static void recover_transfer(uint16_t address)
{
    HAL_StatusTypeDef status;
    OsResult result;
    uint32_t matched;
    bus_interrupts(false);
    if (bus.Mode == HAL_I2C_MODE_MEM &&
        HAL_I2C_GetState(&bus) != HAL_I2C_STATE_READY) {
        result = os_event_clear(&completion, EVENT_ABORTED);
        if (result == OS_SUCCESS) {
            notification_error = OS_SUCCESS;
            phase = TRANSFER_ABORT;
            status = HAL_I2C_Master_Abort_IT(&bus, address);
            diagnostics.abort_status = (uint32_t)status;
            if (status == HAL_OK) {
                bus_interrupts(true);
                result = os_event_wait(&completion, EVENT_ABORTED, OS_EVENT_ANY, true,
                                       BUS_TIMEOUT_MS, &matched);
                bus_interrupts(false);
                if (result == OS_TIMEOUT) {
                    diagnostics.abort_status = HAL_TIMEOUT;
                } else if (result != OS_SUCCESS || notification_error != OS_SUCCESS) {
                    failure(CONTROL_BUS_OS, (uint32_t)(result != OS_SUCCESS ?
                            result : notification_error), 0U);
                    diagnostics.abort_status = HAL_ERROR;
                }
            }
        } else {
            failure(CONTROL_BUS_OS, (uint32_t)result, 0U);
            diagnostics.abort_status = HAL_ERROR;
        }
    }
    phase = TRANSFER_IDLE;
    if (HAL_I2C_GetState(&bus) != HAL_I2C_STATE_READY ||
        __HAL_I2C_GET_FLAG(&bus, I2C_FLAG_BUSY) != RESET) {
        /* Quiesce old IRQs before the caller's stack buffer can disappear. */
        status = HAL_I2C_DeInit(&bus);
        __HAL_RCC_I2C3_FORCE_RESET();
        __HAL_RCC_I2C3_RELEASE_RESET();
        if (status == HAL_OK) {
            status = HAL_I2C_Init(&bus);
        }
        if (status == HAL_OK) {
            status = HAL_I2CEx_ConfigAnalogFilter(&bus, I2C_ANALOGFILTER_ENABLE);
        }
        diagnostics.recoveries++;
        diagnostics.recovery_status = (uint32_t)status;
        ready = status == HAL_OK;
    }
    HAL_NVIC_ClearPendingIRQ(I2C3_EV_IRQn);
    HAL_NVIC_ClearPendingIRQ(I2C3_ER_IRQn);
    if (ready) {
        bus_interrupts(true);
    }
}

static bool interrupt_transfer(uint16_t address, uint16_t reg, uint16_t width,
                               uint8_t *data, uint16_t count, bool write)
{
    HAL_StatusTypeDef status;
    uint32_t error;
    uint32_t matched;
    OsResult result = os_event_clear(&completion, EVENT_COMPLETE | EVENT_ABORTED);
    if (result != OS_SUCCESS) {
        return failure(CONTROL_BUS_OS, (uint32_t)result, 0U);
    }
    notification_error = OS_SUCCESS;
    completion_status = HAL_OK;
    completion_error = HAL_I2C_ERROR_NONE;
    phase = TRANSFER_IO;
    status = write ? HAL_I2C_Mem_Write_IT(&bus, address, reg, width, data, count) :
                     HAL_I2C_Mem_Read_IT(&bus, address, reg, width, data, count);
    error = HAL_I2C_GetError(&bus);
    if (status == HAL_OK) {
        result = os_event_wait(&completion, EVENT_COMPLETE, OS_EVENT_ANY, true,
                               BUS_TIMEOUT_MS, &matched);
        if (result == OS_SUCCESS && notification_error == OS_SUCCESS) {
            status = completion_status;
            error = completion_error;
        } else if (result == OS_TIMEOUT && notification_error == OS_SUCCESS) {
            status = HAL_TIMEOUT;
            error = HAL_I2C_ERROR_TIMEOUT;
        } else {
            failure(CONTROL_BUS_OS, (uint32_t)(notification_error != OS_SUCCESS ?
                    notification_error : result), 0U);
            recover_transfer(address);
            return false;
        }
    }
    if (status != HAL_OK) {
        failure(CONTROL_BUS_IO, (uint32_t)status, error);
        recover_transfer(address);
        return false;
    }
    return true;
}

static bool transfer(uint16_t address, uint16_t reg, ControlBusRegister width,
                     uint8_t *data, uint16_t count, bool write)
{
    HAL_StatusTypeDef status;
    uint32_t error;
    OsResult result;
    bool transferred;
    if (!valid_context()) {
        return false;
    }
    if (!ready) {
        return failure(CONTROL_BUS_NOT_READY, 0, 0);
    }
    if (data == NULL || count == 0 || width > CONTROL_BUS_REG16 ||
        (width == CONTROL_BUS_REG8 && reg > 255U)) {
        return failure(CONTROL_BUS_ARGUMENT, 0, 0);
    }
    if (task_locking) {
        result = os_mutex_lock(&mutex, BUS_TIMEOUT_MS);
        if (result != OS_SUCCESS) {
            return failure(CONTROL_BUS_OS, (uint32_t)result, 0);
        }
    }
    if (task_locking) {
        transferred = interrupt_transfer(address, reg,
                                          width == CONTROL_BUS_REG8 ? I2C_MEMADD_SIZE_8BIT : I2C_MEMADD_SIZE_16BIT,
                                          data, count, write);
    } else {
        status = write ? HAL_I2C_Mem_Write(&bus, address, reg,
                                      width == CONTROL_BUS_REG8 ? I2C_MEMADD_SIZE_8BIT : I2C_MEMADD_SIZE_16BIT,
                                      data, count, BUS_TIMEOUT_MS) :
                     HAL_I2C_Mem_Read(&bus, address, reg,
                                     width == CONTROL_BUS_REG8 ? I2C_MEMADD_SIZE_8BIT : I2C_MEMADD_SIZE_16BIT,
                                     data, count, BUS_TIMEOUT_MS);
        error = HAL_I2C_GetError(&bus);
        transferred = status == HAL_OK || failure(CONTROL_BUS_IO, (uint32_t)status, error);
    }
    if (task_locking) {
        result = os_mutex_unlock(&mutex);
        if (result != OS_SUCCESS) {
            return failure(CONTROL_BUS_OS, (uint32_t)result, 0);
        }
    }
    return transferred;
}

bool control_bus_read(uint16_t address, uint16_t reg, ControlBusRegister width, uint8_t *data, uint16_t count)
{
    return transfer(address, reg, width, data, count, false);
}

bool control_bus_write(uint16_t address, uint16_t reg, ControlBusRegister width, uint8_t *data, uint16_t count)
{
    return transfer(address, reg, width, data, count, true);
}

void control_bus_get_diagnostics(ControlBusDiagnostics *snapshot)
{
    uint32_t mask;
    assert(snapshot != NULL);
    mask = __get_PRIMASK();
    __disable_irq();
    *snapshot = diagnostics;
    __set_PRIMASK(mask);
}

void control_bus_event_irq(void)
{
    if (ready && task_locking) {
        HAL_I2C_EV_IRQHandler(&bus);
    }
}

void control_bus_error_irq(void)
{
    if (ready && task_locking) {
        HAL_I2C_ER_IRQHandler(&bus);
    }
}
