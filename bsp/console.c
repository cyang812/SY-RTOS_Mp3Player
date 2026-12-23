#include "console.h"
#include <assert.h>
#include <limits.h>
#include <string.h>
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
#define CONSOLE_RX_CAPACITY 256U
#define EVENT_COMPLETE 1U
#define EVENT_RX 1U
#define EVENT_EXT_WAKE 2U

typedef enum {
    TRANSFER_IDLE,
    TRANSFER_IO
} TransferPhase;

static UART_HandleTypeDef uart;
static OsMutex mutex;
static OsEventFlags completion;
static OsEventFlags rx_events;
static uint8_t rx_ring[CONSOLE_RX_CAPACITY];
static volatile uint32_t rx_head;
static volatile uint32_t rx_tail;
static uint8_t mirror_ring[CONSOLE_MIRROR_CAPACITY];
static volatile uint32_t mirror_write_seq;
static volatile uint32_t mirror_stored;
static volatile bool task_tx;
static volatile bool polling_busy;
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

static void enable_rx_interrupt_locked(void)
{
    if (uart.Instance != NULL) {
        uart.Instance->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NCF | USART_ICR_PECF;
        if ((uart.Instance->ISR & USART_ISR_RXNE) != 0U) {
            (void)uart.Instance->RDR;
        }
        uart.Instance->CR1 |= USART_CR1_RXNEIE;
    }
}

static void quiesce_uart(void)
{
    if (uart.gState != HAL_UART_STATE_READY) {
        if (HAL_UART_AbortTransmit(&uart) != HAL_OK ||
            uart.gState != HAL_UART_STATE_READY) {
            HAL_StatusTypeDef reinit;
            bool ready_after;
            uint32_t mask = __get_PRIMASK();
            __disable_irq();
            diagnostics.ready = false;
            __set_PRIMASK(mask);
            reinit = HAL_UART_DeInit(&uart);
            if (reinit == HAL_OK) {
                reinit = HAL_UART_Init(&uart);
            }
            ready_after = reinit == HAL_OK && uart.gState == HAL_UART_STATE_READY;
            mask = __get_PRIMASK();
            __disable_irq();
            diagnostics.ready = ready_after;
            if (ready_after && task_tx) {
                enable_rx_interrupt_locked();
            }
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
    uint32_t mask;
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
    uart.Init.Mode = UART_MODE_TX_RX;
    uart.Init.HwFlowCtl = UART_HWCONTROL_NONE;
    uart.Init.OverSampling = UART_OVERSAMPLING_16;
    uart.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
    uart.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
    result = HAL_UART_Init(&uart);
    if (result != HAL_OK) {
        return fail(CONSOLE_FAULT_INIT, (uint32_t)result, HAL_UART_GetError(&uart));
    }
    mask = __get_PRIMASK();
    __disable_irq();
    diagnostics.ready = true;
    if (task_tx) {
        enable_rx_interrupt_locked();
        HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
        HAL_NVIC_EnableIRQ(USART1_IRQn);
    }
    __set_PRIMASK(mask);
    return true;
}

bool console_enable_task_tx(void)
{
    OsResult result;
    uint32_t mask;
    if (__get_IPSR() != 0U || __get_BASEPRI() != 0U || __get_FAULTMASK() != 0U) {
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
    if (result == OS_SUCCESS) {
        result = os_event_init(&rx_events, 0U);
    }
    if (result != OS_SUCCESS) {
        return fail(CONSOLE_FAULT_OS, (uint32_t)result, 0);
    }
    mask = __get_PRIMASK();
    __disable_irq();
    phase = TRANSFER_IDLE;
    rx_head = 0U;
    rx_tail = 0U;
    task_tx = true;
    enable_rx_interrupt_locked();
    HAL_NVIC_SetPriority(USART1_IRQn, 7U, 0U);
    HAL_NVIC_ClearPendingIRQ(USART1_IRQn);
    HAL_NVIC_EnableIRQ(USART1_IRQn);
    __set_PRIMASK(mask);
    return true;
}

void console_enter_emergency(void)
{
    uint32_t mask = __get_PRIMASK();
    bool quiesce = false;
    __disable_irq();
    task_tx = false;
    phase = TRANSFER_IDLE;
    if (uart.Instance != NULL) {
        uart.Instance->CR1 &= ~USART_CR1_RXNEIE;
    }
    HAL_NVIC_DisableIRQ(USART1_IRQn);
    if (diagnostics.ready && !polling_busy) {
        polling_busy = true;
        quiesce = true;
    }
    __set_PRIMASK(mask);
    if (quiesce) {
        quiesce_uart();
        mask = __get_PRIMASK();
        __disable_irq();
        polling_busy = false;
        __set_PRIMASK(mask);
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
    if (!diagnostics.ready || !task_tx) {
        return;
    }
    if (uart.Instance != NULL) {
        uint32_t isr = uart.Instance->ISR;
        uint32_t rx_err = isr & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE);
        if (rx_err != 0U) {
            uart.Instance->ICR =
                ((rx_err & USART_ISR_ORE) != 0U ? USART_ICR_ORECF : 0U) |
                ((rx_err & USART_ISR_FE) != 0U ? USART_ICR_FECF : 0U) |
                ((rx_err & USART_ISR_NE) != 0U ? USART_ICR_NCF : 0U) |
                ((rx_err & USART_ISR_PE) != 0U ? USART_ICR_PECF : 0U);
            diagnostics.rx_errors++;
        }
        if ((isr & USART_ISR_RXNE) != 0U) {
            uint8_t byte = (uint8_t)(uart.Instance->RDR & 0xFFU);
            uint32_t head = rx_head;
            uint32_t next = (head + 1U) & (CONSOLE_RX_CAPACITY - 1U);
            if (next != rx_tail) {
                rx_ring[head] = byte;
                rx_head = next;
                diagnostics.rx_bytes++;
                (void)os_event_set_from_isr(&rx_events, EVENT_RX);
            } else {
                diagnostics.rx_overflows++;
            }
        }
    }
    if (phase == TRANSFER_IO) {
        HAL_UART_IRQHandler(&uart);
    }
}

bool console_read_byte(uint8_t *byte)
{
    uint32_t mask;
    uint32_t tail;
    if (byte == NULL) {
        return false;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    tail = rx_tail;
    if (tail == rx_head) {
        __set_PRIMASK(mask);
        return false;
    }
    *byte = rx_ring[tail];
    rx_tail = (tail + 1U) & (CONSOLE_RX_CAPACITY - 1U);
    __set_PRIMASK(mask);
    return true;
}

void console_signal_external_rx_from_isr(void)
{
    if (!diagnostics.ready || !task_tx) {
        return;
    }
    (void)os_event_set_from_isr(&rx_events, EVENT_EXT_WAKE);
}

bool console_wait_rx(uint32_t timeout_ms)
{
    uint32_t matched = 0U;
    uint32_t mask;
    uint32_t tail;
    bool has_data;
    if (invalid_context() || !diagnostics.ready || !task_tx) {
        return false;
    }
    if (os_event_clear(&rx_events, EVENT_RX) != OS_SUCCESS) {
        return false;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    tail = rx_tail;
    has_data = tail != rx_head;
    __set_PRIMASK(mask);
    if (has_data) {
        return true;
    }
    if (timeout_ms == 0U) {
        return false;
    }
    if (os_event_wait(&rx_events, EVENT_RX | EVENT_EXT_WAKE, OS_EVENT_ANY, true,
                      timeout_ms, &matched) != OS_SUCCESS) {
        return false;
    }
    if ((matched & EVENT_EXT_WAKE) != 0U) {
        return true;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    tail = rx_tail;
    has_data = tail != rx_head;
    __set_PRIMASK(mask);
    return has_data;
}

static bool polling_write(const unsigned char *bytes, uint16_t count)
{
    HAL_StatusTypeDef result;
    uint32_t start;
    uint32_t elapsed;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (!diagnostics.ready) {
        record_fault_locked(CONSOLE_FAULT_NOT_READY, 0U, 0U);
        __set_PRIMASK(mask);
        return false;
    }
    if (polling_busy) {
        diagnostics.requested_bytes = count;
        diagnostics.remaining_bytes = count;
        diagnostics.elapsed_ms = 0U;
        diagnostics.status_flags = uart.Instance != NULL ? uart.Instance->ISR : 0U;
        record_fault_locked(CONSOLE_FAULT_TRANSMIT, (uint32_t)HAL_BUSY, HAL_UART_ERROR_NONE);
        __set_PRIMASK(mask);
        return false;
    }
    polling_busy = true;
    __set_PRIMASK(mask);

    start = HAL_GetTick();
    result = HAL_UART_Transmit(&uart, bytes, count, CONSOLE_TX_TIMEOUT_MS);
    elapsed = HAL_GetTick() - start;

    mask = __get_PRIMASK();
    __disable_irq();
    polling_busy = false;
    if (elapsed > diagnostics.max_write_ms) {
        diagnostics.max_write_ms = elapsed;
    }
    if (result != HAL_OK) {
        diagnostics.requested_bytes = count;
        diagnostics.remaining_bytes = uart.TxXferCount;
        diagnostics.elapsed_ms = elapsed;
        diagnostics.status_flags = uart.Instance->ISR;
        record_fault_locked(CONSOLE_FAULT_TRANSMIT, (uint32_t)result, HAL_UART_GetError(&uart));
    }
    __set_PRIMASK(mask);
    return result == HAL_OK;
}

static void recover_interrupt_tx(bool capture_error, uint32_t *error,
                                 uint32_t *remaining, uint32_t *flags)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (!task_tx) {
        __set_PRIMASK(mask);
        return;
    }
    HAL_NVIC_DisableIRQ(USART1_IRQn);
    phase = TRANSFER_IDLE;
    if (capture_error) {
        *error = HAL_UART_GetError(&uart);
    }
    *remaining = uart.TxXferCount;
    *flags = uart.Instance->ISR;
    __set_PRIMASK(mask);
    quiesce_uart();
    mask = __get_PRIMASK();
    __disable_irq();
    if (diagnostics.ready && task_tx) {
        HAL_NVIC_EnableIRQ(USART1_IRQn);
    }
    __set_PRIMASK(mask);
}

static bool interrupt_write(const unsigned char *bytes, uint16_t count)
{
    HAL_StatusTypeDef status;
    uint32_t error = HAL_UART_ERROR_NONE;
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
    mask = __get_PRIMASK();
    __disable_irq();
    if (!diagnostics.ready) {
        record_fault_locked(CONSOLE_FAULT_NOT_READY, 0U, 0U);
        __set_PRIMASK(mask);
        return false;
    }
    if (!task_tx) {
        __set_PRIMASK(mask);
        return polling_write(bytes, count);
    }
    notification_error = OS_SUCCESS;
    completion_status = HAL_OK;
    completion_error = HAL_UART_ERROR_NONE;
    phase = TRANSFER_IO;
    __set_PRIMASK(mask);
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
                recover_interrupt_tx(false, &error, &remaining, &flags);
            }
        } else if (os_result == OS_TIMEOUT && notification_error == OS_SUCCESS) {
            status = HAL_TIMEOUT;
            recover_interrupt_tx(true, &error, &remaining, &flags);
        } else {
            recover_interrupt_tx(false, &error, &remaining, &flags);
            return fail(CONSOLE_FAULT_OS,
                        (uint32_t)(notification_error != OS_SUCCESS ?
                                   notification_error : os_result),
                        0U);
        }
    } else {
        elapsed = HAL_GetTick() - start;
        recover_interrupt_tx(true, &error, &remaining, &flags);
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

static void mirror_append(const uint8_t *bytes, size_t count)
{
    uint32_t mask;
    uint32_t start_seq;
    size_t copy_count;
    uint32_t pos;
    size_t first;

    if (bytes == NULL || count == 0U) {
        return;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    if (count >= CONSOLE_MIRROR_CAPACITY) {
        bytes += count - CONSOLE_MIRROR_CAPACITY;
        copy_count = CONSOLE_MIRROR_CAPACITY;
        mirror_write_seq += (uint32_t)count;
        mirror_stored = CONSOLE_MIRROR_CAPACITY;
        start_seq = mirror_write_seq - CONSOLE_MIRROR_CAPACITY;
    } else {
        uint32_t n = (uint32_t)count;
        copy_count = count;
        start_seq = mirror_write_seq;
        mirror_write_seq += n;
        if (mirror_stored + n >= CONSOLE_MIRROR_CAPACITY) {
            mirror_stored = CONSOLE_MIRROR_CAPACITY;
        } else {
            mirror_stored += n;
        }
    }
    pos = start_seq & (CONSOLE_MIRROR_CAPACITY - 1U);
    first = (size_t)(CONSOLE_MIRROR_CAPACITY - pos);
    if (first > copy_count) {
        first = copy_count;
    }
    memcpy(&mirror_ring[pos], bytes, first);
    if (copy_count > first) {
        memcpy(&mirror_ring[0], bytes + first, copy_count - first);
    }
    __set_PRIMASK(mask);
}

bool console_write(const unsigned char *bytes, size_t count)
{
    OsResult os_result;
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
    mirror_append(bytes, count);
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
        ok = polling_write(bytes, (uint16_t)count);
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

uint32_t console_mirror_head_seq(void)
{
    uint32_t mask = __get_PRIMASK();
    uint32_t head;
    __disable_irq();
    head = mirror_write_seq;
    __set_PRIMASK(mask);
    return head;
}

void console_mirror_reset(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    mirror_write_seq = 0U;
    mirror_stored = 0U;
    __set_PRIMASK(mask);
}

size_t console_mirror_read(uint32_t *cursor, uint8_t *dst, size_t cap, uint32_t *dropped_out)
{
    uint32_t mask;
    uint32_t head;
    uint32_t stored;
    uint32_t tail;
    uint32_t cur;
    uint32_t lag;
    uint32_t dropped = 0U;
    size_t to_copy;
    uint32_t pos;
    size_t first;

    if (cursor == NULL || dst == NULL || cap == 0U) {
        if (dropped_out != NULL) {
            *dropped_out = 0U;
        }
        return 0U;
    }

    mask = __get_PRIMASK();
    __disable_irq();
    head = mirror_write_seq;
    stored = mirror_stored;
    tail = head - stored;
    cur = *cursor;
    lag = head - cur;
    if (lag > stored) {
        dropped = lag - stored;
        cur = tail;
        lag = stored;
    }
    to_copy = (cap < (size_t)lag) ? cap : (size_t)lag;
    if (to_copy > 0U) {
        pos = cur & (CONSOLE_MIRROR_CAPACITY - 1U);
        first = (size_t)(CONSOLE_MIRROR_CAPACITY - pos);
        if (first > to_copy) {
            first = to_copy;
        }
        memcpy(dst, &mirror_ring[pos], first);
        if (to_copy > first) {
            memcpy(dst + first, &mirror_ring[0], to_copy - first);
        }
        cur += (uint32_t)to_copy;
    }
    *cursor = cur;
    __set_PRIMASK(mask);

    if (dropped_out != NULL) {
        *dropped_out = dropped;
    }
    return to_copy;
}
