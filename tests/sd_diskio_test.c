#include <assert.h>
#include <process.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "ff.h"
#include "diskio.h"
#include "os.h"
#include "sd_diskio.h"
#include "stm32f7xx_hal.h"

TestCoreControl test_core;
SDMMC_TypeDef test_sdmmc;
DMA_Stream_TypeDef test_dma[2];
GPIO_TypeDef test_gpio[2];
uint32_t test_primask, test_ipsr, test_basepri, test_faultmask;

static bool command_error;
static bool card_busy;
static bool dma_buffer_coherent = true;
static bool fail_abort;
static bool fail_empty_take;
static bool reset_during_transfer;
static bool preempt_during_dma_launch;
static bool sticky_illegal_cmd_once;
static SD_HandleTypeDef *deferred_rx_handle;
static GPIO_PinState card_detect_pin = GPIO_PIN_RESET;
static uint32_t coherency_checks;
static bool completed;
static uint32_t queries;
static uint32_t ticks;
static uint32_t aborts;
static uint32_t sd_deinits;
static uint32_t dma_deinits;
static uint32_t irq_enabled_mask;
static uint32_t irq_disabled_mask;
static uint32_t irq_cleared_mask;
static uint32_t irq_handler_calls;

bool board_dma_buffer_coherent(const void *buffer, size_t size)
{
    assert(buffer != NULL && size == 8U * 512U);
    coherency_checks++;
    return dma_buffer_coherent;
}

OsResult os_semaphore_take(OsSemaphore *semaphore, uint32_t timeout)
{
    (void)semaphore;
    assert(test_primask == 0U && test_basepri == 0U);
    if (timeout != 0U) {
        assert((irq_enabled_mask & 3U) == 3U);
    }
    if (fail_empty_take) {
        assert(timeout == 0);
        fail_empty_take = false;
        return OS_INVALID;
    }
    if (completed) {
        completed = false;
        return OS_SUCCESS;
    }
    assert(timeout == 0);
    return OS_TIMEOUT;
}

OsResult os_semaphore_give_from_isr(OsSemaphore *semaphore)
{
    (void)semaphore;
    assert(!completed);
    completed = true;
    return OS_SUCCESS;
}

void os_delay_ms(uint32_t delay) { ticks += delay; }
uint32_t HAL_GetTick(void) { return ticks; }
uint32_t HAL_SD_GetError(SD_HandleTypeDef *handle) { return handle->ErrorCode; }
HAL_DMA_StateTypeDef HAL_DMA_GetState(DMA_HandleTypeDef *handle) { return handle->State; }
HAL_StatusTypeDef HAL_DMA_Abort(DMA_HandleTypeDef *handle)
{
    handle->State = HAL_DMA_STATE_READY;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_SD_Abort(SD_HandleTypeDef *handle)
{
    (void)handle;
    aborts++;
    return fail_abort ? HAL_ERROR : HAL_OK;
}
HAL_StatusTypeDef HAL_SD_DeInit(SD_HandleTypeDef *handle)
{
    assert(handle != NULL && handle->Instance == SDMMC1);
    assert((handle->Instance->DCTRL & (SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN)) == 0U);
    handle->ErrorCode = HAL_SD_ERROR_NONE;
    handle->State = HAL_SD_STATE_RESET;
    sd_deinits++;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_DMA_DeInit(DMA_HandleTypeDef *handle)
{
    assert(handle != NULL &&
           (handle->Instance == DMA2_Stream3 || handle->Instance == DMA2_Stream6));
    assert(handle->State != HAL_DMA_STATE_BUSY);
    handle->ErrorCode = HAL_DMA_ERROR_NONE;
    handle->State = HAL_DMA_STATE_RESET;
    dma_deinits++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_SD_ReadBlocks_DMA(SD_HandleTypeDef *handle, uint8_t *data,
                                       uint32_t sector, uint32_t count)
{
    assert(sector == 2 && count == 1);
    if (reset_during_transfer) {
        reset_during_transfer = false;
        sd_diskio_reset();
    }
    if (sticky_illegal_cmd_once) {
        sticky_illegal_cmd_once = false;
        /* Reproduce STM32F7 HAL_SD_ReadBlocks_DMA returning 0x2000 (ILLEGAL_CMD)
         * after arming receive_dma + DCTRL when a Clear-Condition 'B' R1 bit was latched. */
        handle->hdmarx->State = HAL_DMA_STATE_BUSY;
        handle->Instance->DCTRL = SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN;
        handle->ErrorCode = HAL_SD_ERROR_ILLEGAL_CMD;
        handle->State = HAL_SD_STATE_READY;
        handle->Context = SD_CONTEXT_NONE;
        return HAL_ERROR;
    }
    if (preempt_during_dma_launch) {
        /* Reproduce STM32F7 race: if PendSV or SD DMA IRQ can preempt between
         * SDMMC_SendCommand(CMD18) and SDMMC_GetCmdResp1(CMD18), SD_DMAReceiveCplt
         * sends CMD12 and wipes CMDREND, causing SDMMC_ERROR_TIMEOUT (0x80000000). */
        if (test_basepri < (15U << (8U - __NVIC_PRIO_BITS)) ||
            (irq_enabled_mask & 3U) != 0U) {
            handle->ErrorCode = HAL_SD_ERROR_TIMEOUT;
            return HAL_ERROR;
        }
        handle->ErrorCode = HAL_SD_ERROR_NONE;
        memset(data, 0x3C, count * 512U);
        deferred_rx_handle = handle;
        return HAL_OK;
    }
    handle->ErrorCode = HAL_SD_ERROR_NONE;
    memset(data, 0x3C, count * 512U);
    HAL_SD_RxCpltCallback(handle);
    return HAL_OK;
}

HAL_SD_CardStateTypeDef HAL_SD_GetCardState(SD_HandleTypeDef *handle)
{
    queries++;
    if (queries == 1 && command_error) {
        handle->ErrorCode |= HAL_SD_ERROR_CMD_CRC_FAIL;
        return HAL_SD_CARD_ERROR;
    }
    if (queries == 1 && card_busy) {
        return HAL_SD_CARD_PROGRAMMING;
    }
    return HAL_SD_CARD_TRANSFER;
}

HAL_StatusTypeDef HAL_DMA_Init(DMA_HandleTypeDef *handle)
{
    handle->State = HAL_DMA_STATE_READY;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_SD_Init(SD_HandleTypeDef *handle)
{
    handle->State = HAL_SD_STATE_READY;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_SD_ConfigWideBusOperation(SD_HandleTypeDef *handle, uint32_t width)
{
    (void)handle;
    (void)width;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_SD_GetCardInfo(SD_HandleTypeDef *handle, HAL_SD_CardInfoTypeDef *info)
{
    (void)handle;
    memset(info, 0, sizeof *info);
    info->LogBlockNbr = 128;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    (void)clocks;
    return HAL_OK;
}
void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *gpio)
{
    (void)port;
    (void)gpio;
}
GPIO_PinState HAL_GPIO_ReadPin(GPIO_TypeDef *port, uint16_t pin)
{
    assert(port == GPIOC && pin == GPIO_PIN_13);
    return card_detect_pin;
}
void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    (void)irq;
    (void)priority;
    (void)subpriority;
}
static uint32_t irq_bit(IRQn_Type irq)
{
    if (irq == DMA2_Stream3_IRQn) {
        return 1U;
    }
    if (irq == SDMMC1_IRQn) {
        return 2U;
    }
    return 4U;
}
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { irq_cleared_mask |= irq_bit(irq); }
void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    irq_enabled_mask |= irq_bit(irq);
    if (irq == DMA2_Stream3_IRQn && deferred_rx_handle != NULL) {
        SD_HandleTypeDef *ready_handle = deferred_rx_handle;
        assert(test_basepri == 0U && test_primask == 0U);
        deferred_rx_handle = NULL;
        HAL_SD_RxCpltCallback(ready_handle);
    }
}
void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    irq_enabled_mask &= ~irq_bit(irq);
    irq_disabled_mask |= irq_bit(irq);
}
void HAL_DMA_IRQHandler(DMA_HandleTypeDef *handle)
{
    assert(handle != NULL && handle->Instance == DMA2_Stream3);
    irq_handler_calls++;
}
void HAL_SD_IRQHandler(SD_HandleTypeDef *handle)
{
    assert(handle != NULL && handle->Instance == SDMMC1);
    irq_handler_calls++;
}

static void hot_swap_recovery_scenario(void)
{
    BYTE data[512];
    SdDiskDiagnostics diagnostics;
    size_t index;

    command_error = true;
    fail_abort = true;
    memset(data, 0xA5, sizeof data);
    assert(disk_initialize(0) == 0);
    assert(disk_read(0, data, 2, 1) == RES_ERROR);
    assert(disk_initialize(0) == STA_NOINIT);
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 3U &&
           diagnostics.hal_error == HAL_SD_ERROR_CMD_CRC_FAIL &&
           diagnostics.abort_status == (uint32_t)HAL_ERROR &&
           diagnostics.resets == 0U);

    HAL_SD_ErrorCallback(NULL);
    completed = true;
    test_sdmmc.DCTRL = SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN;
    irq_disabled_mask = 0U;
    irq_cleared_mask = 0U;
    card_detect_pin = GPIO_PIN_SET;
    sd_diskio_reset();
    assert(sd_deinits == 1U && dma_deinits == 2U && !completed);
    assert(irq_disabled_mask == 3U && irq_cleared_mask == 3U);
    sd_diskio_dma_irq();
    sd_diskio_sd_irq();
    assert(irq_handler_calls == 0U);
    assert(disk_initialize(0) == (STA_NODISK | STA_NOINIT));
    assert(disk_initialize(0) == (STA_NODISK | STA_NOINIT));
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 4U &&
           diagnostics.resets == 1U &&
           diagnostics.unexpected_callbacks == 1U);

    fail_empty_take = true;
    assert(disk_initialize(0) == STA_NOINIT);
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.os_error == (uint32_t)OS_INVALID);

    completed = true;
    card_detect_pin = GPIO_PIN_RESET;
    command_error = false;
    fail_abort = false;
    queries = 0U;
    sd_diskio_reset();
    assert(sd_deinits == 1U && dma_deinits == 2U && !completed);
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.resets == 2U &&
           diagnostics.stage == 0U &&
           diagnostics.hal_error == 0U &&
           diagnostics.os_error == 0U &&
           diagnostics.abort_status == 0U &&
           diagnostics.unexpected_callbacks == 1U);

    assert(disk_initialize(0) == 0);
    sd_diskio_dma_irq();
    sd_diskio_sd_irq();
    assert(irq_handler_calls == 2U);
    reset_during_transfer = true;
    assert(disk_read(0, data, 2, 1) == RES_OK);
    for (index = 0; index < sizeof data; ++index) {
        assert(data[index] == 0x3C);
    }
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.resets == 2U &&
           diagnostics.stage == 0U &&
           diagnostics.hal_error == 0U &&
           diagnostics.os_error == 0U &&
           diagnostics.abort_status == 0U &&
           diagnostics.unexpected_callbacks == 1U);
    puts("PASS: SD disk hot-swap-recovery");
}

static void scenario(const char *name)
{
    BYTE data[512];
    DRESULT result;
    SdDiskDiagnostics diagnostics;
    size_t index;
    test_core.CCR = SCB_CCR_DC_Msk;
    if (strcmp(name, "hot-swap-recovery") == 0) {
        hot_swap_recovery_scenario();
        return;
    }
    dma_buffer_coherent = strcmp(name, "incoherent-dma") != 0;
    command_error = strcmp(name, "command-error") == 0;
    card_busy = strcmp(name, "busy-then-ready") == 0;
    preempt_during_dma_launch = strcmp(name, "preempted-dma-launch") == 0;
    sticky_illegal_cmd_once = strcmp(name, "sticky-illegal-cmd") == 0;
    if (!dma_buffer_coherent) {
        assert(disk_initialize(0) == STA_NOINIT);
        sd_diskio_get_diagnostics(&diagnostics);
        assert(diagnostics.stage == 5U && coherency_checks == 1U);
        assert((disk_status(0) & STA_NOINIT) != 0);
        printf("PASS: SD disk %s\n", name);
        return;
    }
    memset(data, 0xA5, sizeof data);
    assert(disk_initialize(0) == 0);
    assert(coherency_checks == 1U);
    result = disk_read(0, data, 2, 1);
    sd_diskio_get_diagnostics(&diagnostics);
    if (command_error) {
        assert(result == RES_ERROR);
        assert(diagnostics.hal_error == HAL_SD_ERROR_CMD_CRC_FAIL);
        assert(aborts == 1 && (disk_status(0) & STA_NOINIT) != 0);
        for (index = 0; index < sizeof data; ++index) {
            assert(data[index] == 0xA5);
        }
    } else if (strcmp(name, "sticky-illegal-cmd") == 0) {
        assert(result == RES_OK && diagnostics.hal_error == 0 && aborts == 1U);
        assert((test_sdmmc.DCTRL & (SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN)) == 0U);
        for (index = 0; index < sizeof data; ++index) {
            assert(data[index] == 0x3C);
        }
    } else {
        assert(result == RES_OK && diagnostics.hal_error == 0 && aborts == 0);
        for (index = 0; index < sizeof data; ++index) {
            assert(data[index] == 0x3C);
        }
    }
    printf("PASS: SD disk %s\n", name);
}

int main(int argc, char **argv)
{
    static const char *cases[] = {
        "ready", "busy-then-ready", "command-error", "incoherent-dma",
        "hot-swap-recovery", "preempted-dma-launch", "sticky-illegal-cmd"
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
            fprintf(stderr, "FAIL: SD disk %s (exit %lld)\n", cases[index], (long long)code);
            failed = true;
        }
    }
    return failed ? 1 : 0;
}
