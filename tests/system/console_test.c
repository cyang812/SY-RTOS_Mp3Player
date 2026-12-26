#include <assert.h>
#include <limits.h>
#include <process.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "console.h"
#include "board.h"
#include "os.h"
#include "stm32f7xx_hal.h"

size_t __write(int handle, const unsigned char *bytes, size_t count);
void __exit(int status);

TestCoreControl test_core;
USART_TypeDef test_usart;
GPIO_TypeDef test_uart_gpio[2];
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static UART_HandleTypeDef *active_uart;
static bool init_error;
static bool locked;
static bool uart_irq_enabled;
static bool irq_priority_set;
static uint32_t irq_priority;
static uint32_t mutex_inits;
static uint32_t event_inits;
static uint32_t lock_calls;
static uint32_t unlock_calls;
static uint32_t wait_calls;
static OsEventFlags *tx_event_handle;
static OsEventFlags *rx_event_handle;
static bool rx_wait_inject;
static uint8_t rx_wait_byte;
static bool ext_wake_inject;
static OsResult lock_result = OS_SUCCESS;
static HAL_StatusTypeDef tx_result = HAL_OK;
static HAL_StatusTypeDef it_start_result = HAL_OK;
static uint32_t tx_error;
static uint32_t transmissions;
static uint32_t transmit_entries;
static uint32_t it_transmissions;
static uint32_t aborts;
static uint32_t inits;
static uint32_t deinits;
static const uint8_t *pending_bytes;
static uint16_t pending_count;
static bool pending_tx;
static bool early_completion;
static bool tx_timeout;
static bool emergency_on_wait;
static bool preempt_polling_tx;
static bool stuck_abort;
static bool irq_tx_error;
static uint16_t timeout_remaining;
static unsigned char sent[8192];
static uint16_t sent_count;
static uint32_t pins;
static uint32_t ticks;
static uint32_t transmit_ms = 3;
static jmp_buf exit_stop;
static uint32_t exit_fault;

OsResult os_mutex_init(OsMutex *mutex, OsMutexType type)
{
    assert(mutex != NULL && type == OS_MUTEX_NORMAL);
    memset(mutex, 0, sizeof *mutex);
    mutex_inits++;
    return OS_SUCCESS;
}

OsResult os_mutex_lock(OsMutex *mutex, uint32_t timeout)
{
    (void)mutex;
    assert(test_ipsr == 0U && test_primask == 0U && timeout == 150U);
    lock_calls++;
    if (lock_result != OS_SUCCESS) {
        return lock_result;
    }
    assert(!locked);
    locked = true;
    return OS_SUCCESS;
}

OsResult os_mutex_unlock(OsMutex *mutex)
{
    (void)mutex;
    assert(locked && test_ipsr == 0U && test_primask == 0U);
    unlock_calls++;
    locked = false;
    return OS_SUCCESS;
}

OsResult os_event_init(OsEventFlags *events, uint32_t initial)
{
    assert(events != NULL && initial == 0U);
    memset(events, 0, sizeof *events);
    if (event_inits == 0U) {
        tx_event_handle = events;
    } else if (event_inits == 1U) {
        rx_event_handle = events;
    }
    event_inits++;
    return OS_SUCCESS;
}

OsResult os_event_clear(OsEventFlags *events, uint32_t bits)
{
    assert(events != NULL && test_ipsr == 0U && bits != 0U);
    if (events == tx_event_handle) {
        assert(locked);
    }
    events->bits &= ~bits;
    return OS_SUCCESS;
}

OsResult os_event_set_from_isr(OsEventFlags *events, uint32_t bits)
{
    assert(events != NULL && test_ipsr != 0U && bits != 0U);
    events->bits |= bits;
    return OS_SUCCESS;
}

OsResult os_event_wait(OsEventFlags *events, uint32_t bits, OsEventMode mode,
                       bool clear, uint32_t timeout, uint32_t *matched)
{
    assert(events != NULL && matched != NULL);
    assert(test_ipsr == 0U && test_primask == 0U);
    assert(mode == OS_EVENT_ANY && clear);
    if (events == rx_event_handle) {
        if ((events->bits & bits) == 0U && ext_wake_inject) {
            ext_wake_inject = false;
            test_ipsr = (uint32_t)ETH_IRQn + 16U;
            console_signal_external_rx_from_isr();
            test_ipsr = 0U;
        }
        if ((events->bits & bits) == 0U && rx_wait_inject) {
            rx_wait_inject = false;
            test_usart.RDR = rx_wait_byte;
            test_usart.ISR = USART_ISR_RXNE;
            test_ipsr = (uint32_t)USART1_IRQn + 16U;
            console_uart_irq();
            test_ipsr = 0U;
            test_usart.ISR = 0U;
        }
        *matched = events->bits & bits;
        if (*matched == 0U) {
            return OS_TIMEOUT;
        }
        events->bits &= ~*matched;
        return OS_SUCCESS;
    }
    assert(locked && timeout == 100U);
    wait_calls++;
    ticks += transmit_ms;
    if ((events->bits & bits) == 0U && pending_tx) {
        if (emergency_on_wait) {
            console_enter_emergency();
            assert(!uart_irq_enabled && aborts == 1U && deinits == 0U);
            assert(active_uart->gState == HAL_UART_STATE_READY && active_uart->TxXferCount == 0U);
            active_uart->gState = HAL_UART_STATE_BUSY_TX;
            active_uart->TxXferCount = timeout_remaining;
            active_uart->ErrorCode = HAL_UART_ERROR_FE;
        } else if (tx_timeout) {
            active_uart->TxXferCount = timeout_remaining;
        } else {
            test_ipsr = (uint32_t)USART1_IRQn + 16U;
            console_uart_irq();
            test_ipsr = 0U;
        }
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
    assert(irq == USART1_IRQn && priority == 7U && subpriority == 0U);
    irq_priority_set = true;
    irq_priority = priority;
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq)
{
    assert(irq == USART1_IRQn);
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    assert(irq == USART1_IRQn && test_primask != 0U);
    uart_irq_enabled = true;
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    assert(irq == USART1_IRQn && test_primask != 0U);
    uart_irq_enabled = false;
}

void board_fail_stop(uint32_t fault)
{
    exit_fault = fault;
    longjmp(exit_stop, 1);
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    assert(clocks->PeriphClockSelection == RCC_PERIPHCLK_USART1);
    assert(clocks->Usart1ClockSelection == RCC_USART1CLKSOURCE_PCLK2);
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *gpio)
{
    assert(gpio->Mode == GPIO_MODE_AF_PP && gpio->Alternate == GPIO_AF7_USART1);
    assert(gpio->Pull == GPIO_PULLUP);
    if (port == GPIOA) {
        assert(gpio->Pin == GPIO_PIN_9);
        pins |= 1U;
    } else {
        assert(port == GPIOB && gpio->Pin == GPIO_PIN_7);
        pins |= 2U;
    }
}

HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *handle)
{
    ConsoleDiagnostics snapshot;
    console_get_diagnostics(&snapshot);
    assert(!snapshot.ready);
    assert(handle->Instance == USART1 && pins == 3U);
    assert(handle->Init.BaudRate == 115200U);
    assert(handle->Init.WordLength == UART_WORDLENGTH_8B);
    assert(handle->Init.StopBits == UART_STOPBITS_1);
    assert(handle->Init.Parity == UART_PARITY_NONE);
    assert(handle->Init.Mode == UART_MODE_TX_RX);
    assert(handle->Init.HwFlowCtl == UART_HWCONTROL_NONE);
    assert(handle->Init.OverSampling == UART_OVERSAMPLING_16);
    handle->ErrorCode = HAL_UART_ERROR_NONE;
    active_uart = handle;
    inits++;
    if (init_error) {
        handle->gState = HAL_UART_STATE_RESET;
        handle->RxState = HAL_UART_STATE_RESET;
        return HAL_ERROR;
    }
    handle->gState = HAL_UART_STATE_READY;
    handle->RxState = HAL_UART_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_DeInit(UART_HandleTypeDef *handle)
{
    ConsoleDiagnostics snapshot;
    console_get_diagnostics(&snapshot);
    assert(!snapshot.ready);
    assert(handle == active_uart && !uart_irq_enabled);
    deinits++;
    pending_tx = false;
    pending_bytes = NULL;
    pending_count = 0U;
    handle->pTxBuffPtr = NULL;
    handle->TxXferCount = 0U;
    handle->TxISR = NULL;
    handle->ErrorCode = HAL_UART_ERROR_NONE;
    handle->gState = HAL_UART_STATE_RESET;
    handle->RxState = HAL_UART_STATE_RESET;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *handle,
                                   const uint8_t *bytes, uint16_t count, uint32_t timeout)
{
    assert(test_ipsr == 0 && test_primask == 0);
    assert(timeout == 100U && count <= sizeof sent && bytes != NULL);
    transmit_entries++;
    if (handle->gState != HAL_UART_STATE_READY) {
        return HAL_BUSY;
    }
    transmissions++;
    handle->ErrorCode = HAL_UART_ERROR_NONE;
    handle->gState = HAL_UART_STATE_BUSY_TX;
    handle->TxXferSize = count;
    handle->TxXferCount = count;
    if (preempt_polling_tx) {
        static const unsigned char nested[] = "xy";
        ConsoleDiagnostics nested_diag;
        preempt_polling_tx = false;
        handle->TxXferCount = (uint16_t)(count - 1U);
        test_usart.ISR = UART_FLAG_TXE;
        console_enter_emergency();
        assert(!uart_irq_enabled && aborts == 1U && deinits == 0U);
        assert(handle->gState == HAL_UART_STATE_BUSY_TX);
        assert(handle->TxXferCount == (uint16_t)(count - 1U));
        assert(__write(1, nested, 2) == SIZE_MAX);
        assert(transmit_entries == 1U && transmissions == 1U && aborts == 1U);
        assert(handle->gState == HAL_UART_STATE_BUSY_TX);
        assert(handle->TxXferCount == (uint16_t)(count - 1U));
        console_get_diagnostics(&nested_diag);
        assert(nested_diag.ready && nested_diag.fault == CONSOLE_FAULT_TRANSMIT);
        assert(nested_diag.hal_status == HAL_BUSY && nested_diag.hal_error == HAL_UART_ERROR_NONE);
        assert(nested_diag.requested_bytes == 2U && nested_diag.remaining_bytes == 2U);
        assert(nested_diag.elapsed_ms == 0U && nested_diag.status_flags == UART_FLAG_TXE);
    }
    assert(handle->gState == HAL_UART_STATE_BUSY_TX && handle->TxXferCount > 0U);
    sent_count = count;
    memcpy(sent, bytes, count);
    handle->TxXferCount = tx_result == HAL_OK ? 0U : (uint16_t)(count - 1U);
    handle->ErrorCode = tx_error;
    handle->gState = HAL_UART_STATE_READY;
    ticks += transmit_ms;
    return tx_result;
}

HAL_StatusTypeDef HAL_UART_Transmit_IT(UART_HandleTypeDef *handle,
                                      const uint8_t *bytes, uint16_t count)
{
    assert(handle == active_uart && locked && uart_irq_enabled);
    assert(test_ipsr == 0U && test_primask == 0U);
    assert(bytes != NULL && count > 0U && count <= sizeof sent);
    it_transmissions++;
    if (handle->gState != HAL_UART_STATE_READY) {
        return HAL_BUSY;
    }
    if (it_start_result != HAL_OK) {
        handle->TxXferCount = count;
        handle->ErrorCode = tx_error;
        return it_start_result;
    }
    pending_bytes = bytes;
    pending_count = count;
    pending_tx = true;
    handle->pTxBuffPtr = bytes;
    handle->TxXferSize = count;
    handle->TxXferCount = count;
    handle->ErrorCode = HAL_UART_ERROR_NONE;
    handle->gState = HAL_UART_STATE_BUSY_TX;
    if (early_completion) {
        test_ipsr = (uint32_t)USART1_IRQn + 16U;
        console_uart_irq();
        test_ipsr = 0U;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_UART_AbortTransmit(UART_HandleTypeDef *handle)
{
    assert(handle == active_uart && !uart_irq_enabled);
    aborts++;
    if (stuck_abort) {
        return HAL_OK;
    }
    pending_tx = false;
    pending_bytes = NULL;
    pending_count = 0U;
    handle->pTxBuffPtr = NULL;
    handle->TxXferCount = 0U;
    handle->TxISR = NULL;
    handle->gState = HAL_UART_STATE_READY;
    return HAL_OK;
}

void HAL_UART_IRQHandler(UART_HandleTypeDef *handle)
{
    assert(handle == active_uart && uart_irq_enabled && test_ipsr != 0U);
    if (!pending_tx) {
        return;
    }
    pending_tx = false;
    if (irq_tx_error) {
        handle->TxXferCount = (uint16_t)(pending_count - 1U);
        handle->ErrorCode = tx_error;
        HAL_UART_ErrorCallback(handle);
        return;
    }
    memcpy(sent, pending_bytes, pending_count);
    sent_count = pending_count;
    handle->pTxBuffPtr = pending_bytes + pending_count;
    handle->TxXferCount = 0U;
    handle->gState = HAL_UART_STATE_READY;
    HAL_UART_TxCpltCallback(handle);
}

uint32_t HAL_GetTick(void)
{
    return ticks;
}

uint32_t HAL_UART_GetError(const UART_HandleTypeDef *handle)
{
    return handle->ErrorCode;
}

static void scenario(const char *name)
{
    static const unsigned char data[] = "abc";
    ConsoleDiagnostics diagnostics;
    if (strcmp(name, "library-exit") == 0) {
        if (setjmp(exit_stop) == 0) {
            __exit(0);
            assert(!"Library termination returned");
        }
        assert(exit_fault == 7U && transmissions == 0);
    } else if (strcmp(name, "not-ready") == 0) {
        assert(!console_enable_task_tx());
        console_get_diagnostics(&diagnostics);
        assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_NOT_READY);
        assert(diagnostics.failures == 1 && transmissions == 0);
        assert(__write(1, data, 3) == SIZE_MAX);
        console_get_diagnostics(&diagnostics);
        assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_NOT_READY);
        assert(diagnostics.failures == 2 && transmissions == 0);
    } else if (strcmp(name, "init-error") == 0) {
        init_error = true;
        assert(!console_init());
        console_get_diagnostics(&diagnostics);
        assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_INIT);
        assert(diagnostics.hal_status == HAL_ERROR);
    } else if (strcmp(name, "init-context") == 0) {
        test_basepri = 0x10U;
        assert(!console_init());
        assert(test_basepri == 0x10U);
        test_basepri = 0;
        test_faultmask = 1;
        assert(!console_init());
        assert(test_faultmask == 1);
        test_faultmask = 0;
        console_get_diagnostics(&diagnostics);
        assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_CONTEXT);
        assert(diagnostics.failures == 2 && pins == 0 && transmissions == 0);
    } else {
        assert(console_init());
        if (strcmp(name, "stdio") == 0) {
            assert(__write(1, data, 3) == 3);
            assert(sent_count == 3 && memcmp(sent, data, 3) == 0);
            assert(__write(2, data, 3) == 3);
            assert(__write(-1, NULL, 0) == 0);
            assert(__write(1, NULL, 0) == 0);
            assert(console_write(NULL, 0));
            assert(transmissions == 2);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.max_write_ms == 3 && diagnostics.requested_bytes == 0);
            assert(__write(4, data, 3) == SIZE_MAX);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_ARGUMENT && transmissions == 2);
        } else if (strcmp(name, "arguments") == 0) {
            assert(!console_write(NULL, 1));
            assert(!console_write(data, (size_t)UINT16_MAX + 1));
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_ARGUMENT);
            assert(diagnostics.failures == 2 && transmissions == 0);
        } else if (strcmp(name, "context") == 0) {
            test_ipsr = 16;
            assert(__write(1, data, 3) == SIZE_MAX);
            test_ipsr = 0;
            test_primask = 1;
            assert(__write(1, data, 3) == SIZE_MAX);
            assert(test_primask == 1);
            test_primask = 0;
            test_basepri = 0x10U;
            assert(__write(1, data, 3) == SIZE_MAX);
            assert(test_basepri == 0x10U);
            test_basepri = 0;
            test_faultmask = 1;
            assert(__write(1, data, 3) == SIZE_MAX);
            assert(test_faultmask == 1);
            test_faultmask = 0;
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_CONTEXT);
            assert(diagnostics.failures == 4 && transmissions == 0);
        } else if (strcmp(name, "task-tx") == 0) {
            test_ipsr = 16U;
            assert(!console_enable_task_tx());
            test_ipsr = 0U;
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_CONTEXT && diagnostics.failures == 1U);

            test_basepri = 0x10U;
            assert(!console_enable_task_tx());
            assert(test_basepri == 0x10U);
            test_basepri = 0U;
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_CONTEXT && diagnostics.failures == 2U);

            test_faultmask = 1U;
            assert(!console_enable_task_tx());
            assert(test_faultmask == 1U);
            test_faultmask = 0U;
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_CONTEXT && diagnostics.failures == 3U);

            assert(!uart_irq_enabled);
            test_primask = 1U;
            assert(console_enable_task_tx());
            assert(test_primask == 1U);
            assert(irq_priority_set && irq_priority == 7U && uart_irq_enabled);
            assert((test_usart.CR1 & USART_CR1_RXNEIE) != 0U);
            assert(mutex_inits == 1U && event_inits == 2U);
            assert(console_enable_task_tx());
            assert(test_primask == 1U);
            assert(mutex_inits == 1U && event_inits == 2U);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.failures == 3U);
            test_primask = 0U;

            transmit_ms = 12U;
            assert(__write(1, data, 3) == 3);
            assert(!locked && transmissions == 0U && it_transmissions == 1U);
            assert(lock_calls == 1U && unlock_calls == 1U && wait_calls == 1U);
            assert(sent_count == 3U && memcmp(sent, data, 3) == 0);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.ready && diagnostics.max_write_ms == 12U);

            early_completion = true;
            transmit_ms = 2U;
            assert(__write(1, data, 3) == 3);
            early_completion = false;
            assert(!locked && transmissions == 0U && it_transmissions == 2U);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.max_write_ms == 12U);

            irq_tx_error = true;
            tx_error = HAL_UART_ERROR_FE;
            test_usart.ISR = USART_ISR_FE;
            assert(__write(1, data, 3) == SIZE_MAX);
            irq_tx_error = false;
            tx_error = 0U;
            assert(!locked && uart_irq_enabled);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_TRANSMIT);
            assert(diagnostics.hal_status == HAL_ERROR && diagnostics.hal_error == HAL_UART_ERROR_FE);
            assert(diagnostics.remaining_bytes == 2U && diagnostics.status_flags == USART_ISR_FE);

            lock_result = OS_TIMEOUT;
            assert(__write(1, data, 3) == SIZE_MAX);
            lock_result = OS_SUCCESS;
            assert(!locked);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.fault == CONSOLE_FAULT_OS && diagnostics.os_error == (uint32_t)OS_TIMEOUT);
        } else if (strcmp(name, "task-timeout-abort") == 0) {
            assert(console_enable_task_tx());
            tx_timeout = true;
            timeout_remaining = 2U;
            transmit_ms = 100U;
            test_usart.ISR = UART_FLAG_TXE;
            assert(__write(1, data, 3) == SIZE_MAX);
            assert(!locked && aborts == 1U && deinits == 0U && uart_irq_enabled);
            assert(active_uart->TxXferCount == 0U && active_uart->gState == HAL_UART_STATE_READY);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_TRANSMIT);
            assert(diagnostics.failures == 1U && diagnostics.hal_status == HAL_TIMEOUT);
            assert(diagnostics.requested_bytes == 3U && diagnostics.remaining_bytes == 2U);
            assert(diagnostics.elapsed_ms == 100U && diagnostics.status_flags == UART_FLAG_TXE);
            assert(diagnostics.max_write_ms == 100U);

            tx_timeout = false;
            transmit_ms = 4U;
            memset(sent, 0, sizeof sent);
            sent_count = 0U;
            assert(__write(1, data, 3) == 3);
            assert(!locked && sent_count == 3U && memcmp(sent, data, 3) == 0);
        } else if (strcmp(name, "task-stuck-reinit") == 0) {
            unsigned char stack_buf[3] = {'x', 'y', 'z'};
            assert(console_enable_task_tx());
            tx_timeout = true;
            stuck_abort = true;
            timeout_remaining = 2U;
            transmit_ms = 100U;
            test_usart.ISR = UART_FLAG_TXE;
            assert(__write(1, stack_buf, sizeof stack_buf) == SIZE_MAX);
            assert(!locked && aborts == 1U && deinits == 1U && inits == 2U && uart_irq_enabled);

            memset(stack_buf, 0x5AU, sizeof stack_buf);
            test_ipsr = (uint32_t)USART1_IRQn + 16U;
            console_uart_irq();
            test_ipsr = 0U;
            assert(sent_count == 0U);

            tx_timeout = false;
            stuck_abort = false;
            transmit_ms = 3U;
            assert(__write(1, data, 3) == 3);
            assert(!locked && sent_count == 3U && memcmp(sent, data, 3) == 0);
        } else if (strcmp(name, "task-rx") == 0) {
            uint8_t byte = 0U;
            uint32_t i;
            assert(!console_wait_rx(10U));
            assert(!console_read_byte(&byte));
            assert(console_enable_task_tx());
            assert((test_usart.CR1 & USART_CR1_RXNEIE) != 0U);

            /* Inject a line via ISR and read it back in FIFO order. */
            {
                static const char input[] = "ping\r\n";
                for (i = 0U; i < sizeof input - 1U; ++i) {
                    test_usart.RDR = (uint8_t)input[i];
                    test_usart.ISR = USART_ISR_RXNE;
                    test_ipsr = (uint32_t)USART1_IRQn + 16U;
                    console_uart_irq();
                    test_ipsr = 0U;
                }
                test_usart.ISR = 0U;
                assert(console_wait_rx(50U));
                for (i = 0U; i < sizeof input - 1U; ++i) {
                    assert(console_read_byte(&byte));
                    assert(byte == (uint8_t)input[i]);
                }
                assert(!console_read_byte(&byte));
            }

            /* console_wait_rx blocks until ISR delivers a byte. */
            rx_wait_inject = true;
            rx_wait_byte = 'Q';
            assert(console_wait_rx(50U));
            assert(console_read_byte(&byte) && byte == 'Q');
            assert(!console_wait_rx(10U));

            /* RX error flags are cleared in ICR and counted without faulting TX. */
            test_usart.ICR = 0U;
            test_usart.ISR = USART_ISR_ORE | USART_ISR_FE;
            test_ipsr = (uint32_t)USART1_IRQn + 16U;
            console_uart_irq();
            test_ipsr = 0U;
            test_usart.ISR = 0U;
            assert((test_usart.ICR & (USART_ICR_ORECF | USART_ICR_FECF)) ==
                   (USART_ICR_ORECF | USART_ICR_FECF));
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.rx_errors == 1U && diagnostics.failures == 0U);

            /* Ring buffer holds 255 bytes; extra bytes increment rx_overflows. */
            for (i = 0U; i < 260U; ++i) {
                test_usart.RDR = (uint8_t)(i & 0xFFU);
                test_usart.ISR = USART_ISR_RXNE;
                test_ipsr = (uint32_t)USART1_IRQn + 16U;
                console_uart_irq();
                test_ipsr = 0U;
            }
            test_usart.ISR = 0U;
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.rx_overflows == 5U);
            for (i = 0U; i < 255U; ++i) {
                assert(console_read_byte(&byte) && byte == (uint8_t)(i & 0xFFU));
            }
            assert(!console_read_byte(&byte));

            /* Emergency mode disables RXNEIE cleanly. */
            console_enter_emergency();
            assert((test_usart.CR1 & USART_CR1_RXNEIE) == 0U);
            assert(!console_wait_rx(10U));
        } else if (strcmp(name, "task-ext-wake") == 0) {
            uint8_t byte = 0U;
            /* Pre-OS / pre-task_tx signal is a safe no-op. */
            test_ipsr = (uint32_t)ETH_IRQn + 16U;
            console_signal_external_rx_from_isr();
            test_ipsr = 0U;

            assert(console_enable_task_tx());

            /* Signal raised before wait wakes console_wait_rx immediately without touching rx_ring. */
            test_ipsr = (uint32_t)ETH_IRQn + 16U;
            console_signal_external_rx_from_isr();
            test_ipsr = 0U;
            assert(console_wait_rx(50U));
            assert(!console_read_byte(&byte));
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.rx_bytes == 0U && diagnostics.rx_overflows == 0U &&
                   diagnostics.rx_errors == 0U);

            /* Event is auto-cleared so the next idle wait times out. */
            assert(!console_wait_rx(10U));

            /* Signal raised during wait wakes console_wait_rx without touching rx_ring. */
            ext_wake_inject = true;
            assert(console_wait_rx(50U));
            assert(!ext_wake_inject);
            assert(!console_read_byte(&byte));
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.rx_bytes == 0U && diagnostics.rx_overflows == 0U &&
                   diagnostics.rx_errors == 0U);

            /* Emergency mode turns external wake back into a safe no-op. */
            console_enter_emergency();
            test_ipsr = (uint32_t)ETH_IRQn + 16U;
            console_signal_external_rx_from_isr();
            test_ipsr = 0U;
            assert(!console_wait_rx(10U));
        } else if (strcmp(name, "mirror-boot") == 0) {
            static const char msg1[] = "[boot] clock ok\r\n";
            static const char msg2[] = "[boot] sdram ok\r\n";
            uint8_t buf[128];
            uint32_t cur = 0U;
            uint32_t dropped = 99U;
            size_t n;
            size_t total = (sizeof msg1 - 1U) + (sizeof msg2 - 1U);

            console_mirror_reset();
            assert(console_mirror_head_seq() == 0U);
            assert(console_write((const unsigned char *)msg1, sizeof msg1 - 1U));
            assert(console_write((const unsigned char *)msg2, sizeof msg2 - 1U));
            assert(console_mirror_head_seq() == (uint32_t)total);

            n = console_mirror_read(&cur, buf, sizeof buf, &dropped);
            assert(n == total);
            assert(cur == (uint32_t)total);
            assert(dropped == 0U);
            assert(memcmp(buf, msg1, sizeof msg1 - 1U) == 0);
            assert(memcmp(buf + (sizeof msg1 - 1U), msg2, sizeof msg2 - 1U) == 0);
        } else if (strcmp(name, "mirror-wrap") == 0) {
            static uint8_t pattern[6000];
            static uint8_t buf[CONSOLE_MIRROR_CAPACITY];
            uint32_t cur;
            uint32_t dropped;
            size_t off;
            size_t n;
            size_t i;

            for (i = 0U; i < sizeof pattern; ++i) {
                pattern[i] = (uint8_t)((i * 131U + (i >> 8)) & 0xFFU);
            }

            /* Incremental writes totaling 6000 bytes wrap cleanly across 4096. */
            console_mirror_reset();
            for (off = 0U; off < sizeof pattern; off += 100U) {
                assert(console_write(&pattern[off], 100U));
            }
            assert(console_mirror_head_seq() == 6000U);
            cur = 0U;
            dropped = 0U;
            n = console_mirror_read(&cur, buf, sizeof buf, &dropped);
            assert(n == CONSOLE_MIRROR_CAPACITY);
            assert(cur == 6000U);
            assert(dropped == 6000U - CONSOLE_MIRROR_CAPACITY);
            assert(memcmp(buf, &pattern[6000U - CONSOLE_MIRROR_CAPACITY], CONSOLE_MIRROR_CAPACITY) == 0);

            /* Single large write >= CONSOLE_MIRROR_CAPACITY plus partial reads. */
            console_mirror_reset();
            assert(console_write(&pattern[0], 300U));
            assert(console_write(&pattern[300], 5700U));
            assert(console_mirror_head_seq() == 6000U);
            cur = 0U;
            dropped = 0U;
            n = console_mirror_read(&cur, buf, 1000U, &dropped);
            assert(n == 1000U);
            assert(dropped == 6000U - CONSOLE_MIRROR_CAPACITY);
            assert(cur == (6000U - CONSOLE_MIRROR_CAPACITY) + 1000U);
            assert(memcmp(buf, &pattern[6000U - CONSOLE_MIRROR_CAPACITY], 1000U) == 0);

            n = console_mirror_read(&cur, buf, sizeof buf, &dropped);
            assert(n == CONSOLE_MIRROR_CAPACITY - 1000U);
            assert(dropped == 0U);
            assert(cur == 6000U);
            assert(memcmp(buf, &pattern[(6000U - CONSOLE_MIRROR_CAPACITY) + 1000U],
                          CONSOLE_MIRROR_CAPACITY - 1000U) == 0);
        } else if (strcmp(name, "mirror-tx-fail") == 0) {
            static const char poll_err[] = "uart err line\r\n";
            static const char irq_err[] = "irq err\r\n";
            uint8_t buf[64];
            uint32_t cur = 0U;
            uint32_t dropped = 99U;
            size_t n;

            console_mirror_reset();
            tx_result = HAL_ERROR;
            tx_error = HAL_UART_ERROR_ORE;
            assert(!console_write((const unsigned char *)poll_err, sizeof poll_err - 1U));
            tx_result = HAL_OK;
            tx_error = 0U;
            assert(console_mirror_head_seq() == sizeof poll_err - 1U);
            n = console_mirror_read(&cur, buf, sizeof buf, &dropped);
            assert(n == sizeof poll_err - 1U);
            assert(cur == sizeof poll_err - 1U);
            assert(dropped == 0U);
            assert(memcmp(buf, poll_err, sizeof poll_err - 1U) == 0);

            assert(console_enable_task_tx());
            irq_tx_error = true;
            tx_error = HAL_UART_ERROR_FE;
            assert(!console_write((const unsigned char *)irq_err, sizeof irq_err - 1U));
            irq_tx_error = false;
            tx_error = 0U;
            assert(console_mirror_head_seq() == (sizeof poll_err - 1U) + (sizeof irq_err - 1U));
            n = console_mirror_read(&cur, buf, sizeof buf, &dropped);
            assert(n == sizeof irq_err - 1U);
            assert(cur == (sizeof poll_err - 1U) + (sizeof irq_err - 1U));
            assert(dropped == 0U);
            assert(memcmp(buf, irq_err, sizeof irq_err - 1U) == 0);
        } else if (strcmp(name, "mirror-edge") == 0) {
            static const char msg[] = "hello";
            uint8_t buf[16];
            uint32_t cur;
            uint32_t dropped;

            console_mirror_reset();
            assert(console_write((const unsigned char *)msg, sizeof msg - 1U));
            assert(console_mirror_head_seq() == 5U);

            cur = console_mirror_head_seq();
            dropped = 99U;
            assert(console_mirror_read(&cur, buf, sizeof buf, &dropped) == 0U);
            assert(cur == 5U && dropped == 0U);

            cur = 0U;
            dropped = 99U;
            assert(console_mirror_read(&cur, buf, 0U, &dropped) == 0U);
            assert(cur == 0U && dropped == 0U);

            dropped = 99U;
            assert(console_mirror_read(NULL, buf, sizeof buf, &dropped) == 0U);
            assert(dropped == 0U);

            dropped = 99U;
            assert(console_mirror_read(&cur, NULL, sizeof buf, &dropped) == 0U);
            assert(cur == 0U && dropped == 0U);

            assert(console_mirror_read(&cur, buf, sizeof buf, NULL) == 5U);
            assert(cur == 5U && memcmp(buf, msg, 5U) == 0);
            assert(console_mirror_head_seq() == 5U);
        } else if (strcmp(name, "emergency-mid-tx") == 0) {
            static const unsigned char fatal_msg[] = "fatal";
            assert(console_enable_task_tx());
            emergency_on_wait = true;
            timeout_remaining = 4U;
            transmit_ms = 100U;
            test_usart.ISR = UART_FLAG_TXE;
            assert(__write(1, data, 3) == SIZE_MAX);
            emergency_on_wait = false;
            assert(!locked && lock_calls == 1U && unlock_calls == 1U);
            assert(!uart_irq_enabled && aborts == 1U && deinits == 0U);
            assert(it_transmissions == 1U && transmissions == 0U && transmit_entries == 0U);
            assert(active_uart->gState == HAL_UART_STATE_BUSY_TX && active_uart->TxXferCount == 4U);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_TRANSMIT);
            assert(diagnostics.hal_status == HAL_TIMEOUT && diagnostics.hal_error == HAL_UART_ERROR_NONE);
            assert(diagnostics.requested_bytes == 3U && diagnostics.remaining_bytes == 0U);
            assert(diagnostics.status_flags == 0U);

            active_uart->gState = HAL_UART_STATE_READY;
            active_uart->TxXferCount = 0U;
            active_uart->ErrorCode = HAL_UART_ERROR_NONE;
            locked = true;
            lock_calls = 0U;
            unlock_calls = 0U;
            transmit_ms = 5U;
            preempt_polling_tx = true;
            assert(__write(1, fatal_msg, 5) == 5);
            assert(!uart_irq_enabled && aborts == 1U && deinits == 0U);
            assert(lock_calls == 0U && unlock_calls == 0U && locked);
            assert(transmit_entries == 1U && transmissions == 1U && it_transmissions == 1U);
            assert(sent_count == 5U && memcmp(sent, fatal_msg, 5) == 0);

            assert(__write(1, data, 3) == 3);
            assert(transmit_entries == 2U && transmissions == 2U && it_transmissions == 1U);
            assert(sent_count == 3U && memcmp(sent, data, 3) == 0);

            stuck_abort = true;
            active_uart->gState = HAL_UART_STATE_BUSY_TX;
            console_enter_emergency();
            assert(!uart_irq_enabled && aborts == 2U && deinits == 1U && inits == 2U);
            assert(active_uart->gState == HAL_UART_STATE_READY);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.ready);
            assert(__write(1, data, 3) == 3);
            assert(transmissions == 3U && it_transmissions == 1U);

            init_error = true;
            active_uart->gState = HAL_UART_STATE_BUSY_TX;
            console_enter_emergency();
            assert(!uart_irq_enabled && aborts == 3U && deinits == 2U && inits == 3U);
            console_get_diagnostics(&diagnostics);
            assert(!diagnostics.ready);
            assert(__write(1, data, 3) == SIZE_MAX);
            console_get_diagnostics(&diagnostics);
            assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_NOT_READY);
        } else {
            tx_result = strcmp(name, "timeout") == 0 || strcmp(name, "tick-wrap") == 0 ?
                        HAL_TIMEOUT : HAL_ERROR;
            tx_error = tx_result == HAL_TIMEOUT ? HAL_UART_ERROR_NONE : HAL_UART_ERROR_ORE;
            transmit_ms = 101;
            if (strcmp(name, "tick-wrap") == 0) {
                ticks = UINT32_MAX - 50U;
            }
            test_usart.ISR = UART_FLAG_TXE;
            assert(__write(1, data, 3) == SIZE_MAX);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_TRANSMIT);
            assert(diagnostics.failures == 1 && diagnostics.hal_status == (uint32_t)tx_result);
            assert(diagnostics.hal_error == tx_error);
            assert(diagnostics.requested_bytes == 3 && diagnostics.remaining_bytes == 2);
            assert(diagnostics.elapsed_ms == 101 && diagnostics.status_flags == UART_FLAG_TXE);
            assert(diagnostics.max_write_ms == 101);
            tx_result = HAL_OK;
            tx_error = 0;
            transmit_ms = 125;
            test_usart.ISR = UART_FLAG_TC;
            assert(__write(1, data, 3) == 3);
            console_get_diagnostics(&diagnostics);
            assert(diagnostics.failures == 1 && diagnostics.fault == CONSOLE_FAULT_TRANSMIT);
            assert(diagnostics.requested_bytes == 3 && diagnostics.remaining_bytes == 2);
            assert(diagnostics.elapsed_ms == 101 && diagnostics.status_flags == UART_FLAG_TXE);
            assert(diagnostics.max_write_ms == 125);
        }
    }
    assert(test_primask == 0 && test_basepri == 0 && test_faultmask == 0);
    printf("PASS: console %s\n", name);
}

int main(int argc, char **argv)
{
    static const char *cases[] = {
        "not-ready", "init-error", "init-context", "stdio", "arguments", "context",
        "timeout", "tick-wrap", "tx-error", "library-exit",
        "task-tx", "task-rx", "task-ext-wake", "task-timeout-abort", "task-stuck-reinit", "emergency-mid-tx",
        "mirror-boot", "mirror-wrap", "mirror-tx-fail", "mirror-edge"
    };
    size_t index;
    bool failed = false;
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    if (argc == 2) {
        scenario(argv[1]);
        return 0;
    }
    for (index = 0; index < sizeof cases / sizeof cases[0]; ++index) {
        intptr_t code = _spawnl(_P_WAIT, argv[0], argv[0], cases[index], (char *)NULL);
        if (code != 0) {
            fprintf(stderr, "FAIL: console %s (exit %lld)\n", cases[index], (long long)code);
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
