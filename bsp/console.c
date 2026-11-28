#include "console.h"
#include <assert.h>
#include <limits.h>
#include "board.h"
#include "os.h"
#include "stm32f7xx_hal.h"

#ifdef __ICCARM__
#include <LowLevelIOInterface.h>
#else
#define _LLIO_ERROR ((size_t)-1)
#define _LLIO_STDOUT 1
#define _LLIO_STDERR 2
size_t __write(int handle, const unsigned char *bytes, size_t count);
void __exit(int status);
#endif

#define CONSOLE_LOCK_TIMEOUT_MS 150U
#define CONSOLE_TX_TIMEOUT_MS 100U
#define EVENT_COMPLETE 1U

typedef enum {
    TRANSFER_IDLE,
    TRANSFER_IO
} TransferPhase;

static UART_HandleTypeDef uart;
static OsMutex mutex;
static OsEventFlags completion;
static volatile bool task_tx;
static volatile TransferPhase phase;
static volatile HAL_StatusTypeDef completion_status;
static volatile uint32_t completion_error;
static volatile OsResult notification_error;
static volatile ConsoleDiagnostics diagnostics;

static bool invalid_context(void)
{
    return __get_IPSR() != 0 || __get_PRIMASK() != 0 ||
           __get_BASEPRI() != 0 || __get_FAULTMASK() != 0;
}

static void record_fault_locked(ConsoleFault fault, uint32_t status, uint32_t error)
{
    diagnostics.fault = fault;
    diagnostics.failures++;
    if (fault == CONSOLE_FAULT_OS) {
        diagnostics.os_error = status;
    } else {
        diagnostics.hal_status = status;
        diagnostics.hal_error = error;
    }
}

static bool fail(ConsoleFault fault, uint32_t status, uint32_t error)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    record_fault_locked(fault, status, error);
    __set_PRIMASK(mask);
    return false;
}

static void quiesce_uart(void)
{
    if (uart.gState != HAL_UART_STATE_READY) {
        if (HAL_UART_AbortTransmit(&uart) != HAL_OK ||
            uart.gState != HAL_UART_STATE_READY) {
            HAL_StatusTypeDef status = HAL_UART_DeInit(&uart);
            uint32_t mask;
            if (status == HAL_OK) {
                status = HAL_UART_Init(&uart);
            }
            mask = __get_PRIMASK();
            __disable_irq();
            diagnostics.ready = status == HAL_OK && uart.gState == HAL_UART_STATE_READY;
            __set_PRIMASK(mask);
        }
    }
    HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
}

bool console_init(void)
{
    RCC_PeriphCLKInitTypeDef clocks = {0};
    GPIO_InitTypeDef gpio = {0};
    HAL_StatusTypeDef result;
    if (invalid_context()) {
        return fail(CONSOLE_FAULT_CONTEXT, 0, 0);
    }
    if (diagnostics.ready) {
        return true;
    }
    clocks.PeriphClockSelection = RCC_PERIPHCLK_USART1;
    clocks.Usart1ClockSelection = RCC_USART1CLKSOURCE_PCLK2;
    result = HAL_RCCEx_PeriphCLKConfig(&clocks);
    if (result != HAL_OK) {
        return fail(CONSOLE_FAULT_INIT, (uint32_t)result, 0);
    }
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_USART1_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_9;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF7_USART1;
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_7;
    HAL_GPIO_Init(GPIOB, &gpio);

    uart.Instance = USART1;
    uart.Init.BaudRate = 115200U;
    uart.Init.WordLength = UART_WORDLENGTH_8B;
    uart.Init.StopBits = UART_STOPBITS_1;
    uart.Init.Parity = UART_PARITY_NONE;
    uart.Init.Mode = UART_MODE_TX;
    uart.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    uart.Init.OverSampling = UART_OVERSAMPLING_16;
    uart.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    uart.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
    result = HAL_UART_Init(&uart);
    if (result != HAL_OK) {
        return fail(CONSOLE_FAULT_INIT, (uint32_t)result, HAL_UART_GetError(&uart));
    }
    diagnostics.ready = true;
    if (task_tx) {
        HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
    }
    return true;
}

bool console_enable_task_tx(void)
{
    OsResult result;
    if (invalid_context()) {
        return fail(CONSOLE_FAULT_CONTEXT, 0, 0);
    }
    if (!diagnostics.ready) {
        return fail(CONSOLE_FAULT_NOT_READY, 0, 0);
    }
    if (task_tx) {
        return true;
    }
    result = os_mutex_init(&mutex, OS_MUTEX_NORMAL);
    if (result == OS_SUCCESS) {
        result = os_event_init(&completion, 0U);
    }
    if (result != OS_SUCCESS) {
        return fail(CONSOLE_FAULT_OS, (uint32_t)result, 0);
    }
    phase = TRANSFER_IDLE;
    task_tx = true;
    HAL_NVIC_SetPriority(USART1_IRQn, 7U, 0U);
    HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    return true;
}

void console_enter_emergency(void)
{
    HAL_NVIC_DisableIRQ(USART1_IRQn);
    task_tx = false;
    phase = TRANSFER_IDLE;
    if (diagnostics.ready) {
        quiesce_uart();
    } else {
        HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
    }
}

static void completed_from_isr(UART_HandleTypeDef *handle, HAL_StatusTypeDef status)
{
    OsResult result;
    if (handle != &uart || phase != TRANSFER_IO) {
        return;
    }
    completion_status = status;
    completion_error = HAL_UART_GetError(&uart);
    phase = TRANSFER_IDLE;
    result = os_event_set_from_isr(&completion, EVENT_COMPLETE);
    if (result != OS_SUCCESS) {
        notification_error = result;
    }
}

void HAL_UART_TxCpltCallback(UART_HandleTypeDef *handle)
{
    completed_from_isr(handle, HAL_OK);
}

void HAL_UART_ErrorCallback(UART_HandleTypeDef *handle)
{
    completed_from_isr(handle, HAL_ERROR);
}

void console_uart_irq(void)
{
    if (diagnostics.ready && task_tx) {
        HAL_UART_IRQHandler(&uart);
    }
}

static bool interrupt_write(const unsigned char *bytes, uint16_t count)
{
    HAL_StatusTypeDef status;
    uint32_t error;
    uint32_t matched;
    uint32_t start;
    uint32_t elapsed;
    uint32_t remaining = 0U;
    uint32_t flags = 0U;
    uint32_t mask;
    OsResult os_result = os_event_clear(&completion, EVENT_COMPLETE);
    if (os_result != OS_SUCCESS) {
        return fail(CONSOLE_FAULT_OS, (uint32_t)os_result, 0U);
    }
    notification_error = OS_SUCCESS;
    completion_status = HAL_OK;
    completion_error = HAL_UART_ERROR_NONE;
    phase = TRANSFER_IO;
    start = HAL_GetTick();
    status = HAL_UART_Transmit_IT(&uart, bytes, count);
    if (status == HAL_OK) {
        os_result = os_event_wait(&completion, EVENT_COMPLETE, OS_EVENT_ANY, true,
                                  CONSOLE_TX_TIMEOUT_MS, &matched);
        elapsed = HAL_GetTick() - start;
        if (os_result == OS_SUCCESS && notification_error == OS_SUCCESS) {
            status = completion_status;
            error = completion_error;
            if (status != HAL_OK) {
                HAL_NVIC_DisableIRQ(USART1_IRQn);
                phase = TRANSFER_IDLE;
                remaining = uart.TxXferCount;
                flags = uart.Instance->ISR;
                quiesce_uart();
                if (diagnostics.ready && task_tx) {
                    HAL_NVIC_EnableIRQ(USART1_IRQn);
                }
            }
        } else if (os_result == OS_TIMEOUT && notification_error == OS_SUCCESS) {
            HAL_NVIC_DisableIRQ(USART1_IRQn);
            phase = TRANSFER_IDLE;
            status = HAL_TIMEOUT;
            error = HAL_UART_GetError(&uart);
            remaining = uart.TxXferCount;
            flags = uart.Instance->ISR;
            quiesce_uart();
            if (diagnostics.ready && task_tx) {
                HAL_NVIC_EnableIRQ(USART1_IRQn);
            }
        } else {
            HAL_NVIC_DisableIRQ(USART1_IRQn);
            phase = TRANSFER_IDLE;
            quiesce_uart();
            if (diagnostics.ready && task_tx) {
                HAL_NVIC_EnableIRQ(USART1_IRQn);
            }
            return fail(CONSOLE_FAULT_OS,
                        (uint32_t)(notification_error != OS_SUCCESS ?
                                   notification_error : os_result),
                        0U);
        }
    } else {
        elapsed = HAL_GetTick() - start;
        HAL_NVIC_DisableIRQ(USART1_IRQn);
        phase = TRANSFER_IDLE;
        error = HAL_UART_GetError(&uart);
        remaining = uart.TxXferCount;
        flags = uart.Instance->ISR;
        quiesce_uart();
        if (diagnostics.ready && task_tx) {
            HAL_NVIC_EnableIRQ(USART1_IRQn);
        }
    }
    mask = __get_PRIMASK();
    __disable_irq();
    if (elapsed > diagnostics.max_write_ms) {
        diagnostics.max_write_ms = elapsed;
    }
    if (status != HAL_OK) {
        diagnostics.requested_bytes = count;
        diagnostics.remaining_bytes = remaining;
        diagnostics.elapsed_ms = elapsed;
        diagnostics.status_flags = flags;
        record_fault_locked(CONSOLE_FAULT_TRANSMIT, (uint32_t)status, error);
    }
    __set_PRIMASK(mask);
    return status == HAL_OK;
}

bool console_write(const unsigned char *bytes, size_t count)
{
    HAL_StatusTypeDef result;
    OsResult os_result;
    uint32_t start;
    uint32_t elapsed;
    uint32_t mask;
    bool locked_mutex = false;
    bool ok;
    if (count == 0) {
        return true;
    }
    if (bytes == NULL || count > UINT16_MAX) {
        return fail(CONSOLE_FAULT_ARGUMENT, 0, 0);
    }
    if (invalid_context()) {
        return fail(CONSOLE_FAULT_CONTEXT, 0, 0);
    }
    if (!diagnostics.ready) {
        return fail(CONSOLE_FAULT_NOT_READY, 0, 0);
    }
    if (task_tx) {
        os_result = os_mutex_lock(&mutex, CONSOLE_LOCK_TIMEOUT_MS);
        if (os_result != OS_SUCCESS) {
            return fail(CONSOLE_FAULT_OS, (uint32_t)os_result, 0);
        }
        locked_mutex = true;
    }
    if (!diagnostics.ready) {
        ok = fail(CONSOLE_FAULT_NOT_READY, 0, 0);
    } else if (locked_mutex && task_tx) {
        ok = interrupt_write(bytes, (uint16_t)count);
    } else {
        start = HAL_GetTick();
        result = HAL_UART_Transmit(&uart, bytes, (uint16_t)count, CONSOLE_TX_TIMEOUT_MS);
        elapsed = HAL_GetTick() - start;
        mask = __get_PRIMASK();
        __disable_irq();
        if (elapsed > diagnostics.max_write_ms) {
            diagnostics.max_write_ms = elapsed;
        }
        if (result != HAL_OK) {
            diagnostics.requested_bytes = (uint32_t)count;
            diagnostics.remaining_bytes = uart.TxXferCount;
            diagnostics.elapsed_ms = elapsed;
            diagnostics.status_flags = uart.Instance->ISR;
            record_fault_locked(CONSOLE_FAULT_TRANSMIT, (uint32_t)result, HAL_UART_GetError(&uart));
        }
        __set_PRIMASK(mask);
        ok = result == HAL_OK;
    }
    if (locked_mutex) {
        os_result = os_mutex_unlock(&mutex);
        if (os_result != OS_SUCCESS) {
            return fail(CONSOLE_FAULT_OS, (uint32_t)os_result, 0);
        }
    }
    return ok;
}

size_t __write(int handle, const unsigned char *bytes, size_t count)
{
    /* IAR uses a null buffer to flush one handle or all handles (-1). */
    if (bytes == NULL) {
        return 0;
    }
    if (handle != _LLIO_STDOUT && handle != _LLIO_STDERR) {
        (void)fail(CONSOLE_FAULT_ARGUMENT, 0, 0);
        return _LLIO_ERROR;
    }
    return console_write(bytes, count) ? count : _LLIO_ERROR;
}

void __exit(int status)
{
    /* DLib's default termination traps to a debugger; firmware must not. */
    (void)status;
    board_fail_stop(7U);
    for (;;) {
    }
}

void console_get_diagnostics(ConsoleDiagnostics *snapshot)
{
    uint32_t mask;
    assert(snapshot != NULL);
    mask = __get_PRIMASK();
    __disable_irq();
    *snapshot = diagnostics;
    __set_PRIMASK(mask);
}
