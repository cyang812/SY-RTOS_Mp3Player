#include "console.h"
#include <assert.h>
#include <limits.h>
#include "board.h"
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

static UART_HandleTypeDef uart;
static ConsoleDiagnostics diagnostics;

static bool invalid_context(void)
{
    return __get_IPSR() != 0 || __get_PRIMASK() != 0 ||
           __get_BASEPRI() != 0 || __get_FAULTMASK() != 0;
}

static void record_fault_locked(ConsoleFault fault, uint32_t status, uint32_t error)
{
    diagnostics.fault = fault;
    diagnostics.failures++;
    diagnostics.hal_status = status;
    diagnostics.hal_error = error;
}

static bool fail(ConsoleFault fault, uint32_t status, uint32_t error)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    record_fault_locked(fault, status, error);
    __set_PRIMASK(mask);
    return false;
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
    return true;
}

bool console_write(const unsigned char *bytes, size_t count)
{
    HAL_StatusTypeDef result;
    uint32_t start;
    uint32_t elapsed;
    uint32_t mask;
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
    start = HAL_GetTick();
    result = HAL_UART_Transmit(&uart, bytes, (uint16_t)count, 100U);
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
    return result == HAL_OK;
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
