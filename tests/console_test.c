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

static bool init_error;
static HAL_StatusTypeDef tx_result = HAL_OK;
static uint32_t tx_error;
static uint32_t transmissions;
static unsigned char sent[16];
static uint16_t sent_count;
static uint32_t pins;
static uint32_t ticks;
static uint32_t transmit_ms = 3;
static jmp_buf exit_stop;
static uint32_t exit_fault;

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
    assert(handle->Instance == USART1 && pins == 3U);
    assert(handle->Init.BaudRate == 115200U);
    assert(handle->Init.WordLength == UART_WORDLENGTH_8B);
    assert(handle->Init.StopBits == UART_STOPBITS_1);
    assert(handle->Init.Parity == UART_PARITY_NONE);
    assert(handle->Init.Mode == UART_MODE_TX);
    assert(handle->Init.HwFlowCtl == UART_HWCONTROL_NONE);
    assert(handle->Init.OverSampling == UART_OVERSAMPLING_16);
    handle->ErrorCode = HAL_UART_ERROR_NONE;
    return init_error ? HAL_ERROR : HAL_OK;
}

HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *handle,
                                   const uint8_t *bytes, uint16_t count, uint32_t timeout)
{
    assert(test_ipsr == 0 && test_primask == 0);
    assert(timeout == 100U && count <= sizeof sent && bytes != NULL);
    transmissions++;
    sent_count = count;
    memcpy(sent, bytes, count);
    handle->TxXferCount = tx_result == HAL_OK ? 0U : (uint16_t)(count - 1U);
    handle->ErrorCode = tx_error;
    ticks += transmit_ms;
    return tx_result;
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
        assert(__write(1, data, 3) == SIZE_MAX);
        console_get_diagnostics(&diagnostics);
        assert(!diagnostics.ready && diagnostics.fault == CONSOLE_FAULT_NOT_READY);
        assert(diagnostics.failures == 1 && transmissions == 0);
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
        "timeout", "tick-wrap", "tx-error", "library-exit"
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
