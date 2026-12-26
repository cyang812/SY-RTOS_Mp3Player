#include "ff.h"
#include "diskio.h"
#include <assert.h>
#include <stdbool.h>
#include <string.h>
#include "os.h"
#include "board.h"
#include "sd_diskio.h"
#include "stm32f7xx_hal.h"

#define SD_TIMEOUT_MS 1000U
#define SD_WRITE_TIMEOUT_MS 3000U
#define SD_BOUNCE_BLOCKS 8U

static SD_HandleTypeDef card;
static DMA_HandleTypeDef receive_dma;
static DMA_HandleTypeDef transmit_dma;
static HAL_SD_CardInfoTypeDef card_info;
static OsSemaphore completion = OS_SEMAPHORE_INITIALIZER(0U, 1U);
static volatile SdDiskDiagnostics diagnostics;
static volatile bool transfer_pending;
static volatile bool transfer_failed;
static DSTATUS status = STA_NOINIT;
static bool detect_configured;
static bool faulted;

#ifdef __ICCARM__
#pragma location = ".dma"
#pragma data_alignment = 32
#endif
static uint32_t bounce[SD_BOUNCE_BLOCKS * 512U / sizeof(uint32_t)];

static bool empty_completion(void)
{
    OsResult result = os_semaphore_take(&completion, 0);
    if (result != OS_TIMEOUT) {
        diagnostics.os_error = (uint32_t)result;
        diagnostics.stage = 1U;
        faulted = true;
        return false;
    }
    return true;
}

static DRESULT fail_transfer(uint32_t stage)
{
    uint32_t mask = __get_PRIMASK();
    diagnostics.stage = stage;
    diagnostics.hal_error = HAL_SD_GetError(&card);
    __disable_irq();
    transfer_pending = false;
    __set_PRIMASK(mask);
    diagnostics.abort_status = (uint32_t)HAL_SD_Abort(&card);
    if (HAL_DMA_GetState(&receive_dma) == HAL_DMA_STATE_BUSY) {
        HAL_StatusTypeDef result = HAL_DMA_Abort(&receive_dma);
        if (result != HAL_OK) {
            diagnostics.abort_status = (uint32_t)result;
        }
    }
    if (HAL_DMA_GetState(&transmit_dma) == HAL_DMA_STATE_BUSY) {
        HAL_StatusTypeDef result = HAL_DMA_Abort(&transmit_dma);
        if (result != HAL_OK) {
            diagnostics.abort_status = (uint32_t)result;
        }
    }
    CLEAR_BIT(card.Instance->DCTRL, SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN);
    HAL_NVIC_DisableIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_DisableIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_DisableIRQ(SDMMC1_IRQn);
    faulted = true;
    status = STA_NOINIT;
    return RES_ERROR;
}

DSTATUS disk_status(BYTE drive)
{
    if (drive != 0) {
        diagnostics.stage = 2U;
        return STA_NOINIT;
    }
    if (detect_configured && HAL_GPIO_ReadPin(GPIOC, GPIO_PIN_13) != GPIO_PIN_RESET) {
        status = STA_NODISK | STA_NOINIT;
    } else if (detect_configured) {
        status = (DSTATUS)(status & (DSTATUS)~STA_NODISK);
    }
    if (faulted) {
        status |= STA_NOINIT;
    }
    return status;
}

DSTATUS disk_initialize(BYTE drive)
{
    GPIO_InitTypeDef gpio = {0};
    RCC_PeriphCLKInitTypeDef clocks = {0};
    HAL_StatusTypeDef result;
    if (drive != 0 || faulted || !empty_completion()) {
        diagnostics.stage = 3U;
        return STA_NOINIT;
    }
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_13;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOC, &gpio);
    detect_configured = true;
    if (disk_status(0) & STA_NODISK) {
        diagnostics.stage = 4U;
        return status;
    }
    if (status == 0) {
        return status;
    }
    if (!board_dma_buffer_coherent(bounce, sizeof bounce)) {
        diagnostics.stage = 5U;
        faulted = true;
        return STA_NOINIT;
    }
    clocks.PeriphClockSelection = RCC_PERIPHCLK_SDMMC1 | RCC_PERIPHCLK_CLK48;
    clocks.Sdmmc1ClockSelection = RCC_SDMMC1CLKSOURCE_CLK48;
    clocks.Clk48ClockSelection = RCC_CLK48SOURCE_PLL;
    result = HAL_RCCEx_PeriphCLKConfig(&clocks);
    if (result != HAL_OK) {
        diagnostics.stage = 6U;
        faulted = true;
        return STA_NOINIT;
    }
    __HAL_RCC_SDMMC1_CLK_ENABLE();
    __HAL_RCC_DMA2_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 | GPIO_PIN_11 | GPIO_PIN_12;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF12_SDMMC1;
    HAL_GPIO_Init(GPIOC, &gpio);
    gpio.Pin = GPIO_PIN_2;
    HAL_GPIO_Init(GPIOD, &gpio);

    receive_dma.Instance = DMA2_Stream3;
    receive_dma.Init.Channel = DMA_CHANNEL_4;
    receive_dma.Init.Direction = DMA_PERIPH_TO_MEMORY;
    receive_dma.Init.PeriphInc = DMA_PINC_DISABLE;
    receive_dma.Init.MemInc = DMA_MINC_ENABLE;
    receive_dma.Init.PeriphDataAlignment = DMA_PDATAALIGN_WORD;
    receive_dma.Init.MemDataAlignment = DMA_MDATAALIGN_WORD;
    receive_dma.Init.Mode = DMA_PFCTRL;
    receive_dma.Init.Priority = DMA_PRIORITY_HIGH;
    receive_dma.Init.FIFOMode = DMA_FIFOMODE_ENABLE;
    receive_dma.Init.FIFOThreshold = DMA_FIFO_THRESHOLD_FULL;
    receive_dma.Init.MemBurst = DMA_MBURST_INC4;
    receive_dma.Init.PeriphBurst = DMA_PBURST_INC4;

    transmit_dma.Instance = DMA2_Stream6;
    transmit_dma.Init = receive_dma.Init;
    transmit_dma.Init.Direction = DMA_MEMORY_TO_PERIPH;
    if (HAL_DMA_Init(&receive_dma) != HAL_OK || HAL_DMA_Init(&transmit_dma) != HAL_OK) {
        diagnostics.stage = 7U;
        faulted = true;
        return STA_NOINIT;
    }
    card.Instance = SDMMC1;
    card.Init.ClockEdge = SDMMC_CLOCK_EDGE_RISING;
    card.Init.ClockBypass = SDMMC_CLOCK_BYPASS_DISABLE;
    card.Init.ClockPowerSave = SDMMC_CLOCK_POWER_SAVE_DISABLE;
    card.Init.BusWide = SDMMC_BUS_WIDE_1B;
    card.Init.HardwareFlowControl = SDMMC_HARDWARE_FLOW_CONTROL_DISABLE;
    card.Init.ClockDiv = 2U;
    __HAL_LINKDMA(&card, hdmarx, receive_dma);
    __HAL_LINKDMA(&card, hdmatx, transmit_dma);
    if (HAL_SD_Init(&card) != HAL_OK ||
        HAL_SD_ConfigWideBusOperation(&card, SDMMC_BUS_WIDE_4B) != HAL_OK ||
        HAL_SD_GetCardInfo(&card, &card_info) != HAL_OK) {
        diagnostics.stage = 8U;
        diagnostics.hal_error = HAL_SD_GetError(&card);
        faulted = true;
        return STA_NOINIT;
    }
    HAL_NVIC_SetPriority(DMA2_Stream3_IRQn, 5U, 0);
    HAL_NVIC_SetPriority(DMA2_Stream6_IRQn, 5U, 0);
    HAL_NVIC_SetPriority(SDMMC1_IRQn, 5U, 0);
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_ClearPendingIRQ(SDMMC1_IRQn);
    HAL_NVIC_EnableIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_EnableIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_EnableIRQ(SDMMC1_IRQn);
    status = 0;
    return status;
}

static HAL_StatusTypeDef launch_read_dma(DWORD sector, UINT blocks)
{
    uint32_t saved_basepri;
    HAL_StatusTypeDef dma_status;
    /* Gate PendSV and SD IRQs across CMD18 launch so SD_DMAReceiveCplt cannot
     * send CMD12 and clear CMDREND before SDMMC_GetCmdResp1 reads STA. */
    HAL_NVIC_DisableIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_DisableIRQ(SDMMC1_IRQn);
    saved_basepri = __get_BASEPRI();
    if (saved_basepri == 0U) {
        __set_BASEPRI(15U << (8U - __NVIC_PRIO_BITS));
    }
    dma_status = HAL_SD_ReadBlocks_DMA(&card, (uint8_t *)bounce, sector, blocks);
    __set_BASEPRI(saved_basepri);
    __ISB();
    return dma_status;
}

static HAL_StatusTypeDef launch_write_dma(uint32_t sector, uint32_t blocks)
{
    uint32_t saved_basepri;
    HAL_StatusTypeDef dma_status;
    /* Gate PendSV and SD TX IRQs across CMD24/CMD25 launch so DMA/SD completion
     * cannot race command-response polling or DPSM configuration. */
    HAL_NVIC_DisableIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_DisableIRQ(SDMMC1_IRQn);
    saved_basepri = __get_BASEPRI();
    if (saved_basepri == 0U) {
        __set_BASEPRI(15U << (8U - __NVIC_PRIO_BITS));
    }
    dma_status = HAL_SD_WriteBlocks_DMA(&card, (uint8_t *)bounce, sector, blocks);
    __set_BASEPRI(saved_basepri);
    __ISB();
    return dma_status;
}

DRESULT disk_read(BYTE drive, BYTE *buffer, DWORD sector, UINT count)
{
    if (drive != 0 || buffer == NULL || count == 0) {
        diagnostics.stage = 9U;
        return RES_PARERR;
    }
    if (disk_status(drive) != 0 || faulted) {
        return RES_NOTRDY;
    }
    if (sector >= card_info.LogBlockNbr || count > card_info.LogBlockNbr - sector) {
        diagnostics.stage = 9U;
        return RES_PARERR;
    }
    while (count != 0) {
        UINT blocks = count > SD_BOUNCE_BLOCKS ? SD_BOUNCE_BLOCKS : count;
        uint32_t start;
        HAL_StatusTypeDef dma_status;
        OsResult result;
        if (!empty_completion()) {
            return fail_transfer(10U);
        }
        transfer_failed = false;
        transfer_pending = true;
        dma_status = launch_read_dma(sector, blocks);
        if (dma_status != HAL_OK) {
            uint32_t err = HAL_SD_GetError(&card);
            /* Clear-Condition 'B' R1 bits (ILLEGAL_CMD / COM_CRC_FAIL) reflect an earlier
             * idle bus command and clear on read while the card still starts the transfer. */
            if (err != HAL_SD_ERROR_NONE &&
                (err & ~(HAL_SD_ERROR_ILLEGAL_CMD | HAL_SD_ERROR_COM_CRC_FAILED)) == 0U) {
                CLEAR_BIT(card.Instance->DCTRL, SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN);
                if (HAL_DMA_GetState(&receive_dma) == HAL_DMA_STATE_BUSY) {
                    (void)HAL_DMA_Abort(&receive_dma);
                }
                card.ErrorCode = HAL_SD_ERROR_NONE;
                (void)HAL_SD_Abort(&card);
                HAL_NVIC_ClearPendingIRQ(DMA2_Stream3_IRQn);
                HAL_NVIC_ClearPendingIRQ(SDMMC1_IRQn);
                transfer_pending = false;
                (void)os_semaphore_take(&completion, 0);
                start = HAL_GetTick();
                while (HAL_SD_GetCardState(&card) != HAL_SD_CARD_TRANSFER) {
                    if (HAL_GetTick() - start >= SD_TIMEOUT_MS) {
                        break;
                    }
                    os_delay_ms(1U);
                }
                card.ErrorCode = HAL_SD_ERROR_NONE;
                transfer_failed = false;
                transfer_pending = true;
                dma_status = launch_read_dma(sector, blocks);
            }
            if (dma_status != HAL_OK) {
                return fail_transfer(11U);
            }
        }
        HAL_NVIC_EnableIRQ(DMA2_Stream3_IRQn);
        HAL_NVIC_EnableIRQ(SDMMC1_IRQn);
        result = os_semaphore_take(&completion, SD_TIMEOUT_MS);
        if (result != OS_SUCCESS) {
            diagnostics.os_error = (uint32_t)result;
            return fail_transfer(12U);
        }
        if (transfer_failed || transfer_pending) {
            return fail_transfer(13U);
        }
        start = HAL_GetTick();
        for (;;) {
            HAL_SD_CardStateTypeDef state = HAL_SD_GetCardState(&card);
            if (HAL_SD_GetError(&card) != HAL_SD_ERROR_NONE) {
                return fail_transfer(14U);
            }
            if (state == HAL_SD_CARD_TRANSFER) {
                break;
            }
            if (HAL_GetTick() - start >= SD_TIMEOUT_MS) {
                return fail_transfer(14U);
            }
            os_delay_ms(1U);
        }
        __DMB();
        memcpy(buffer, bounce, blocks * 512U);
        buffer += blocks * 512U;
        sector += blocks;
        count -= blocks;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE drive, const BYTE *buffer, DWORD sector, UINT count)
{
    if (drive != 0U || buffer == NULL || count == 0U) {
        diagnostics.stage = 15U;
        return RES_PARERR;
    }
    return sd_diskio_write_blocks((uint32_t)sector, (uint32_t)count, buffer) ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    if (disk_status(drive) != 0) {
        return RES_NOTRDY;
    }
    if (command == CTRL_SYNC) {
        return RES_OK;
    }
    if (buffer != NULL && command == GET_SECTOR_COUNT) {
        *(DWORD *)buffer = card_info.LogBlockNbr;
        return RES_OK;
    }
    if (buffer != NULL && command == GET_SECTOR_SIZE) {
        *(WORD *)buffer = 512U;
        return RES_OK;
    }
    diagnostics.stage = 16U;
    return RES_PARERR;
}

bool sd_diskio_media_info(uint32_t *block_count, uint16_t *block_bytes)
{
    if (block_count != NULL) {
        *block_count = 0U;
    }
    if (block_bytes != NULL) {
        *block_bytes = 0U;
    }
    if (block_count == NULL || block_bytes == NULL) {
        return false;
    }
    if (status != 0 && !faulted) {
        (void)disk_initialize(0);
    }
    if (disk_status(0) != 0 || faulted || card_info.LogBlockNbr == 0U) {
        return false;
    }
    *block_count = card_info.LogBlockNbr;
    *block_bytes = 512U;
    return true;
}

bool sd_diskio_read_blocks(uint32_t lba, uint32_t count, uint8_t *dst)
{
    if (status != 0 && !faulted) {
        (void)disk_initialize(0);
    }
    return disk_read(0, dst, (DWORD)lba, (UINT)count) == RES_OK;
}

bool sd_diskio_write_blocks(uint32_t lba, uint32_t count, const uint8_t *src)
{
    if (status != 0 && !faulted) {
        (void)disk_initialize(0);
    }
    if (src == NULL || count == 0U) {
        diagnostics.stage = 17U;
        return false;
    }
    if (disk_status(0) != 0 || faulted) {
        return false;
    }
    if (lba >= card_info.LogBlockNbr || count > card_info.LogBlockNbr - lba) {
        diagnostics.stage = 17U;
        return false;
    }
    while (count != 0U) {
        uint32_t blocks = count > SD_BOUNCE_BLOCKS ? SD_BOUNCE_BLOCKS : count;
        uint32_t start;
        HAL_StatusTypeDef dma_status;
        OsResult result;
        if (!empty_completion()) {
            (void)fail_transfer(18U);
            return false;
        }
        memcpy(bounce, src, blocks * 512U);
        __DMB();
        transfer_failed = false;
        transfer_pending = true;
        dma_status = launch_write_dma(lba, blocks);
        if (dma_status != HAL_OK) {
            uint32_t err = HAL_SD_GetError(&card);
            /* Clear-Condition 'B' R1 bits (ILLEGAL_CMD / COM_CRC_FAIL) reflect an earlier
             * idle bus command and clear on read while the card still starts the transfer. */
            if (err != HAL_SD_ERROR_NONE &&
                (err & ~(HAL_SD_ERROR_ILLEGAL_CMD | HAL_SD_ERROR_COM_CRC_FAILED)) == 0U) {
                CLEAR_BIT(card.Instance->DCTRL, SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN);
                if (HAL_DMA_GetState(&transmit_dma) == HAL_DMA_STATE_BUSY) {
                    (void)HAL_DMA_Abort(&transmit_dma);
                }
                card.ErrorCode = HAL_SD_ERROR_NONE;
                (void)HAL_SD_Abort(&card);
                HAL_NVIC_ClearPendingIRQ(DMA2_Stream6_IRQn);
                HAL_NVIC_ClearPendingIRQ(SDMMC1_IRQn);
                transfer_pending = false;
                (void)os_semaphore_take(&completion, 0U);
                start = HAL_GetTick();
                while (HAL_SD_GetCardState(&card) != HAL_SD_CARD_TRANSFER) {
                    if (HAL_GetTick() - start >= SD_WRITE_TIMEOUT_MS) {
                        break;
                    }
                    os_delay_ms(1U);
                }
                card.ErrorCode = HAL_SD_ERROR_NONE;
                memcpy(bounce, src, blocks * 512U);
                __DMB();
                transfer_failed = false;
                transfer_pending = true;
                dma_status = launch_write_dma(lba, blocks);
            }
            if (dma_status != HAL_OK) {
                (void)fail_transfer(19U);
                return false;
            }
        }
        HAL_NVIC_EnableIRQ(DMA2_Stream6_IRQn);
        HAL_NVIC_EnableIRQ(SDMMC1_IRQn);
        result = os_semaphore_take(&completion, SD_WRITE_TIMEOUT_MS);
        if (result != OS_SUCCESS) {
            diagnostics.os_error = (uint32_t)result;
            (void)fail_transfer(20U);
            return false;
        }
        if (transfer_failed || transfer_pending) {
            (void)fail_transfer(21U);
            return false;
        }
        start = HAL_GetTick();
        for (;;) {
            HAL_SD_CardStateTypeDef state = HAL_SD_GetCardState(&card);
            if (HAL_SD_GetError(&card) != HAL_SD_ERROR_NONE) {
                (void)fail_transfer(22U);
                return false;
            }
            if (state == HAL_SD_CARD_TRANSFER) {
                break;
            }
            if (HAL_GetTick() - start >= SD_WRITE_TIMEOUT_MS) {
                (void)fail_transfer(22U);
                return false;
            }
            os_delay_ms(1U);
        }
        src += blocks * 512U;
        lba += blocks;
        count -= blocks;
    }
    return true;
}

static void complete_transfer(SD_HandleTypeDef *handle, bool failed)
{
    OsResult result;
    if (handle != &card || !transfer_pending) {
        diagnostics.unexpected_callbacks++;
        return;
    }
    transfer_failed = failed;
    diagnostics.hal_error = HAL_SD_GetError(handle);
    transfer_pending = false;
    result = os_semaphore_give_from_isr(&completion);
    if (result != OS_SUCCESS) {
        diagnostics.os_error = (uint32_t)result;
        transfer_failed = true;
    }
}

void HAL_SD_RxCpltCallback(SD_HandleTypeDef *handle)
{
    complete_transfer(handle, HAL_SD_GetError(handle) != HAL_SD_ERROR_NONE);
}

void HAL_SD_TxCpltCallback(SD_HandleTypeDef *handle)
{
    if (handle == &card && handle->Instance != NULL) {
        __HAL_SD_CLEAR_FLAG(handle, SDMMC_STATIC_DATA_FLAGS);
        handle->Context = SD_CONTEXT_NONE;
    }
    complete_transfer(handle, HAL_SD_GetError(handle) != HAL_SD_ERROR_NONE);
}

void HAL_SD_ErrorCallback(SD_HandleTypeDef *handle)
{
    complete_transfer(handle, true);
}

void HAL_SD_AbortCallback(SD_HandleTypeDef *handle)
{
    complete_transfer(handle, true);
}

void sd_diskio_reset(void)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (transfer_pending) {
        __set_PRIMASK(mask);
        return;
    }
    HAL_NVIC_DisableIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_DisableIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_DisableIRQ(SDMMC1_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream3_IRQn);
    HAL_NVIC_ClearPendingIRQ(DMA2_Stream6_IRQn);
    HAL_NVIC_ClearPendingIRQ(SDMMC1_IRQn);
    __set_PRIMASK(mask);
    if (card.Instance != NULL) {
        CLEAR_BIT(card.Instance->DCTRL, SDMMC_DCTRL_DMAEN | SDMMC_DCTRL_DTEN);
        (void)HAL_SD_DeInit(&card);
    }
    if (receive_dma.Instance != NULL) {
        if (HAL_DMA_GetState(&receive_dma) == HAL_DMA_STATE_BUSY) {
            (void)HAL_DMA_Abort(&receive_dma);
        }
        (void)HAL_DMA_DeInit(&receive_dma);
    }
    if (transmit_dma.Instance != NULL) {
        if (HAL_DMA_GetState(&transmit_dma) == HAL_DMA_STATE_BUSY) {
            (void)HAL_DMA_Abort(&transmit_dma);
        }
        (void)HAL_DMA_DeInit(&transmit_dma);
    }
    memset(&card, 0, sizeof card);
    memset(&receive_dma, 0, sizeof receive_dma);
    memset(&transmit_dma, 0, sizeof transmit_dma);
    memset(&card_info, 0, sizeof card_info);
    (void)os_semaphore_take(&completion, 0U);
    mask = __get_PRIMASK();
    __disable_irq();
    faulted = false;
    transfer_pending = false;
    transfer_failed = false;
    status = STA_NOINIT;
    diagnostics.stage = 0U;
    diagnostics.hal_error = 0U;
    diagnostics.os_error = 0U;
    diagnostics.abort_status = 0U;
    diagnostics.resets++;
    __set_PRIMASK(mask);
}

void sd_diskio_dma_irq(void)
{
    if (receive_dma.Instance != NULL) {
        HAL_DMA_IRQHandler(&receive_dma);
    }
}

void sd_diskio_tx_dma_irq(void)
{
    if (transmit_dma.Instance != NULL) {
        HAL_DMA_IRQHandler(&transmit_dma);
    }
}

void sd_diskio_sd_irq(void)
{
    if (card.Instance != NULL) {
        HAL_SD_IRQHandler(&card);
    }
}

void sd_diskio_get_diagnostics(SdDiskDiagnostics *out)
{
    uint32_t mask;
    assert(out != NULL);
    mask = __get_PRIMASK();
    __disable_irq();
    *out = diagnostics;
    __set_PRIMASK(mask);
}
