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
static bool use_sim_media;
static bool simulate_sem_timeout;
static SD_HandleTypeDef *deferred_rx_handle;
static SD_HandleTypeDef *deferred_tx_handle;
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
static uint32_t tx_dma_irq_calls;
static uint32_t programming_polls_remaining;
static uint32_t programming_polls_per_write;
static uint32_t write_dma_calls;
static uint32_t write_log_lba[8];
static uint32_t write_log_blocks[8];
static uint8_t sim_media[128U * 512U];
static const void *coherent_dma_buf;

bool board_dma_buffer_coherent(const void *buffer, size_t size)
{
    assert(buffer != NULL && size == 8U * 512U);
    coherent_dma_buf = buffer;
    coherency_checks++;
    return dma_buffer_coherent;
}

OsResult os_semaphore_take(OsSemaphore *semaphore, uint32_t timeout)
{
    (void)semaphore;
    assert(test_primask == 0U && test_basepri == 0U);
    if (timeout != 0U) {
        assert((irq_enabled_mask & 7U) == 7U);
    }
    if (fail_empty_take) {
        assert(timeout == 0);
        fail_empty_take = false;
        return OS_INVALID;
    }
    if (simulate_sem_timeout && timeout != 0U) {
        simulate_sem_timeout = false;
        ticks += timeout;
        return OS_TIMEOUT;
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
    if (use_sim_media) {
        assert(handle != NULL && data == coherent_dma_buf);
        assert(count >= 1U && count <= 8U);
        assert(sector < 128U && count <= 128U - sector);
        assert(test_basepri >= (15U << (8U - __NVIC_PRIO_BITS)));
        assert((irq_enabled_mask & 3U) == 0U);
        handle->ErrorCode = HAL_SD_ERROR_NONE;
        memcpy(data, sim_media + sector * 512U, count * 512U);
        deferred_rx_handle = handle;
        return HAL_OK;
    }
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

HAL_StatusTypeDef HAL_SD_WriteBlocks_DMA(SD_HandleTypeDef *handle, uint8_t *data,
                                         uint32_t sector, uint32_t count)
{
    assert(handle != NULL && data == coherent_dma_buf);
    assert(count >= 1U && count <= 8U);
    assert(sector < 128U && count <= 128U - sector);
    assert(test_basepri >= (15U << (8U - __NVIC_PRIO_BITS)));
    assert((irq_enabled_mask & 6U) == 0U);
    if (sticky_illegal_cmd_once) {
        sticky_illegal_cmd_once = false;
        handle->hdmatx->State = HAL_DMA_STATE_BUSY;
        handle->Instance->DCTRL = SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN;
        handle->ErrorCode = HAL_SD_ERROR_ILLEGAL_CMD | HAL_SD_ERROR_COM_CRC_FAILED;
        handle->State = HAL_SD_STATE_READY;
        handle->Context = SD_CONTEXT_NONE;
        return HAL_ERROR;
    }
    if (write_dma_calls < sizeof write_log_lba / sizeof write_log_lba[0]) {
        write_log_lba[write_dma_calls] = sector;
        write_log_blocks[write_dma_calls] = count;
    }
    write_dma_calls++;
    memcpy(sim_media + sector * 512U, data, count * 512U);
    programming_polls_remaining = programming_polls_per_write;
    handle->ErrorCode = HAL_SD_ERROR_NONE;
    handle->State = HAL_SD_STATE_BUSY;
    handle->Context = (count > 1U ? SD_CONTEXT_WRITE_MULTIPLE_BLOCK : SD_CONTEXT_WRITE_SINGLE_BLOCK) |
                      SD_CONTEXT_DMA;
    if (!simulate_sem_timeout) {
        deferred_tx_handle = handle;
    } else {
        handle->hdmatx->State = HAL_DMA_STATE_BUSY;
        handle->Instance->DCTRL = SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN;
    }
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
    if (programming_polls_remaining > 0U) {
        programming_polls_remaining--;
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
    assert(irq == DMA2_Stream6_IRQn);
    return 4U;
}
void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq) { irq_cleared_mask |= irq_bit(irq); }
void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    irq_enabled_mask |= irq_bit(irq);
    if ((irq_enabled_mask & 3U) == 3U && deferred_rx_handle != NULL) {
        SD_HandleTypeDef *ready_handle = deferred_rx_handle;
        assert(test_basepri == 0U && test_primask == 0U);
        deferred_rx_handle = NULL;
        HAL_SD_RxCpltCallback(ready_handle);
    }
    if ((irq_enabled_mask & 6U) == 6U && deferred_tx_handle != NULL) {
        SD_HandleTypeDef *ready_handle = deferred_tx_handle;
        assert(test_basepri == 0U && test_primask == 0U);
        deferred_tx_handle = NULL;
        ready_handle->State = HAL_SD_STATE_READY;
        HAL_SD_TxCpltCallback(ready_handle);
    }
}
void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    irq_enabled_mask &= ~irq_bit(irq);
    irq_disabled_mask |= irq_bit(irq);
}
void HAL_DMA_IRQHandler(DMA_HandleTypeDef *handle)
{
    assert(handle != NULL &&
           (handle->Instance == DMA2_Stream3 || handle->Instance == DMA2_Stream6));
    if (handle->Instance == DMA2_Stream6) {
        tx_dma_irq_calls++;
    } else {
        irq_handler_calls++;
    }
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
    assert(irq_disabled_mask == 7U && irq_cleared_mask == 7U);
    sd_diskio_dma_irq();
    sd_diskio_tx_dma_irq();
    sd_diskio_sd_irq();
    assert(irq_handler_calls == 0U && tx_dma_irq_calls == 0U);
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
    sd_diskio_tx_dma_irq();
    sd_diskio_sd_irq();
    assert(irq_handler_calls == 2U && tx_dma_irq_calls == 1U);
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

static void block_write_readback_scenario(void)
{
    uint8_t write_buf[10U * 512U];
    uint8_t read_buf[10U * 512U];
    uint32_t blocks = 999U;
    uint16_t sector_bytes = 999U;
    SdDiskDiagnostics diagnostics;
    size_t i;

    use_sim_media = true;
    memset(sim_media, 0xE5, sizeof sim_media);
    for (i = 0U; i < sizeof write_buf; ++i) {
        write_buf[i] = (uint8_t)(((i / 512U) * 37U + (i & 0xFFU)) ^ 0x5AU);
    }

    /* FatFs disk_write rejects invalid drive, NULL buffer, and zero count with RES_PARERR. */
    assert(disk_write(1U, write_buf, 20U, 1U) == RES_PARERR);
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 15U && write_dma_calls == 0U);
    diagnostics.stage = 0U;
    assert(disk_write(0U, NULL, 20U, 1U) == RES_PARERR);
    assert(disk_write(0U, write_buf, 20U, 0U) == RES_PARERR);
    sd_diskio_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 15U && write_dma_calls == 0U);

    /* Null pointer guards on sd_diskio_media_info. */
    assert(!sd_diskio_media_info(NULL, &sector_bytes) && sector_bytes == 0U);
    assert(!sd_diskio_media_info(&blocks, NULL) && blocks == 0U);

    /* Cold uninitialized sd_diskio_media_info auto-initializes SDMMC and enables RX/TX/SD IRQs. */
    blocks = 0U;
    sector_bytes = 0U;
    assert(sd_diskio_media_info(&blocks, &sector_bytes));
    assert(blocks == 128U && sector_bytes == 512U);
    assert((irq_enabled_mask & 7U) == 7U);
    sd_diskio_tx_dma_irq();
    assert(tx_dma_irq_calls == 1U);

    /* FatFs disk_write forwards valid writes to sd_diskio_write_blocks and maps errors to RES_ERROR. */
    assert(disk_write(1U, write_buf, 12U, 2U) == RES_PARERR);
    assert(disk_write(0U, NULL, 12U, 2U) == RES_PARERR);
    assert(disk_write(0U, write_buf, 12U, 0U) == RES_PARERR);
    assert(write_dma_calls == 0U);
    assert(disk_write(0U, write_buf, 12U, 2U) == RES_OK);
    assert(write_dma_calls == 1U && write_log_lba[0] == 12U && write_log_blocks[0] == 2U);
    memset(read_buf, 0, sizeof read_buf);
    assert(disk_read(0U, read_buf, 12U, 2U) == RES_OK);
    assert(memcmp(read_buf, write_buf, 2U * 512U) == 0);
    assert(disk_write(0U, write_buf, 128U, 1U) == RES_ERROR);
    assert(write_dma_calls == 1U);
    write_dma_calls = 0U;

    /* Reject NULL, zero-count, out-of-range, and uint32_t-overflow LBAs without touching DMA. */
    assert(!sd_diskio_write_blocks(20U, 0U, write_buf));
    assert(!sd_diskio_write_blocks(20U, 1U, NULL));
    assert(!sd_diskio_write_blocks(128U, 1U, write_buf));
    assert(!sd_diskio_write_blocks(120U, 9U, write_buf));
    assert(!sd_diskio_write_blocks(UINT32_MAX, 2U, write_buf));
    assert(!sd_diskio_write_blocks(10U, UINT32_MAX, write_buf));
    assert(!sd_diskio_read_blocks(20U, 0U, read_buf));
    assert(!sd_diskio_read_blocks(20U, 1U, NULL));
    assert(!sd_diskio_read_blocks(128U, 1U, read_buf));
    assert(!sd_diskio_read_blocks(120U, 9U, read_buf));
    assert(!sd_diskio_read_blocks(UINT32_MAX, 2U, read_buf));
    assert(!sd_diskio_read_blocks(10U, UINT32_MAX, read_buf));
    assert(write_dma_calls == 0U);

    /* 10-sector write splits into 8 + 2 via .dma bounce and polls HAL_SD_CARD_PROGRAMMING -> TRANSFER. */
    programming_polls_per_write = 3U;
    ticks = 0U;
    assert(sd_diskio_write_blocks(20U, 10U, write_buf));
    assert(write_dma_calls == 2U);
    assert(write_log_lba[0] == 20U && write_log_blocks[0] == 8U);
    assert(write_log_lba[1] == 28U && write_log_blocks[1] == 2U);
    assert(ticks == 6U);

    /* Reset to cold STA_NOINIT and verify sd_diskio_read_blocks auto-inits and reads back identically. */
    sd_diskio_reset();
    memset(read_buf, 0, sizeof read_buf);
    assert(sd_diskio_read_blocks(20U, 10U, read_buf));
    assert(memcmp(read_buf, write_buf, sizeof write_buf) == 0);

    /* Sticky Clear-Condition 'B' (ILLEGAL_CMD | COM_CRC_FAILED) on write retries once cleanly. */
    sticky_illegal_cmd_once = true;
    aborts = 0U;
    write_dma_calls = 0U;
    programming_polls_per_write = 1U;
    assert(sd_diskio_write_blocks(40U, 1U, write_buf));
    assert(aborts == 1U && write_dma_calls == 1U);
    assert((test_sdmmc.DCTRL & (SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN)) == 0U);

    /* Card stuck in HAL_SD_CARD_PROGRAMMING beyond 3000 ms write timeout faults cleanly. */
    programming_polls_per_write = 3005U;
    ticks = 0U;
    irq_disabled_mask = 0U;
    assert(!sd_diskio_write_blocks(42U, 1U, write_buf));
    assert(ticks >= 3000U);
    assert((irq_disabled_mask & 7U) == 7U);
    blocks = 55U;
    sector_bytes = 512U;
    assert(!sd_diskio_media_info(&blocks, &sector_bytes));
    assert(blocks == 0U && sector_bytes == 0U);
    assert(disk_write(0U, write_buf, 42U, 1U) == RES_ERROR);

    /* Reset + card absent returns false, zeroes media info, and disk_write returns RES_ERROR. */
    programming_polls_remaining = 0U;
    programming_polls_per_write = 0U;
    card_detect_pin = GPIO_PIN_SET;
    sd_diskio_reset();
    blocks = 77U;
    sector_bytes = 512U;
    assert(!sd_diskio_media_info(&blocks, &sector_bytes));
    assert(blocks == 0U && sector_bytes == 0U);
    assert(disk_write(0U, write_buf, 42U, 1U) == RES_ERROR);

    /* Semaphore timeout on write aborts transmit_dma and disables all 3 SD IRQs. */
    card_detect_pin = GPIO_PIN_RESET;
    sd_diskio_reset();
    simulate_sem_timeout = true;
    ticks = 0U;
    irq_disabled_mask = 0U;
    assert(!sd_diskio_write_blocks(10U, 2U, write_buf));
    assert(ticks == 3000U);
    assert((test_sdmmc.DCTRL & (SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN)) == 0U);
    assert((irq_disabled_mask & 7U) == 7U);

    puts("PASS: SD disk block-write-readback");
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
    if (strcmp(name, "block-write-readback") == 0) {
        block_write_readback_scenario();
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
        "hot-swap-recovery", "preempted-dma-launch", "sticky-illegal-cmd",
        "block-write-readback"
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
