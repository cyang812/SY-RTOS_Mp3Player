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

static bool command_error;
static bool card_busy;
static bool dma_buffer_coherent = true;
static uint32_t coherency_checks;
static bool completed;
static uint32_t queries;
static uint32_t ticks;
static uint32_t aborts;

bool board_dma_buffer_coherent(const void *buffer, size_t size)
{
    assert(buffer != NULL && size == 8U * 512U);
    coherency_checks++;
    return dma_buffer_coherent;
}

OsResult os_semaphore_take(OsSemaphore *semaphore, uint32_t timeout)
{
    (void)semaphore;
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
    return HAL_OK;
}

HAL_StatusTypeDef HAL_SD_ReadBlocks_DMA(SD_HandleTypeDef *handle, uint8_t *data,
                                       uint32_t sector, uint32_t count)
{
    assert(sector == 2 && count == 1);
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
    (void)port;
    (void)pin;
    return GPIO_PIN_RESET;
}
void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    (void)irq;
    (void)priority;
    (void)subpriority;
}
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_EnableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_NVIC_DisableIRQ(IRQn_Type irq) { (void)irq; }
void HAL_DMA_IRQHandler(DMA_HandleTypeDef *handle) { (void)handle; }
void HAL_SD_IRQHandler(SD_HandleTypeDef *handle) { (void)handle; }

static void scenario(const char *name)
{
    BYTE data[512];
    DRESULT result;
    SdDiskDiagnostics diagnostics;
    size_t index;
    test_core.CCR = SCB_CCR_DC_Msk;
    dma_buffer_coherent = strcmp(name, "incoherent-dma") != 0;
    command_error = strcmp(name, "command-error") == 0;
    card_busy = strcmp(name, "busy-then-ready") == 0;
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
    static const char *cases[] = {"ready", "busy-then-ready", "command-error", "incoherent-dma"};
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
