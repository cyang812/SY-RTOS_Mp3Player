#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "sbsfu_qspi.h"
#include "stm32f7xx_hal.h"

QUADSPI_TypeDef test_quadspi;
GPIO_TypeDef test_gpio[2];
GPIO_TypeDef test_uart_gpio[2];
GPIO_TypeDef test_gpio_e;

static uint8_t sim_flash[0x01000000U];
static uint32_t sim_ticks;
static unsigned qspi_cmd_count;
static bool qspi_wel;
static uint32_t qspi_pending_inst;
static uint32_t qspi_pending_addr;
static uint32_t qspi_pending_len;
static uint32_t sim_wip_polls;
static uint32_t sim_wip_step_ms;
static bool fail_cmd;
static uint32_t last_prescaler;
static unsigned deinit_calls;

uint32_t HAL_GetTick(void)
{
    return sim_ticks;
}

void HAL_GPIO_Init(GPIO_TypeDef *GPIOx, GPIO_InitTypeDef *GPIO_Init)
{
    assert(GPIOx != NULL && GPIO_Init != NULL);
}

void HAL_GPIO_DeInit(GPIO_TypeDef *GPIOx, uint32_t GPIO_Pin)
{
    assert(GPIOx != NULL && GPIO_Pin != 0U);
}

HAL_StatusTypeDef HAL_QSPI_DeInit(QSPI_HandleTypeDef *hqspi)
{
    assert(hqspi != NULL);
    hqspi->State = HAL_QSPI_STATE_RESET;
    ++deinit_calls;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Init(QSPI_HandleTypeDef *hqspi)
{
    assert(hqspi != NULL && hqspi->Instance == QUADSPI);
    last_prescaler = hqspi->Init.ClockPrescaler;
    assert(last_prescaler >= 4U); /* <= 43.2 MHz at 216 MHz HCLK; must stay <= 50 MHz for 1-line JEDEC */
    hqspi->State = HAL_QSPI_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Abort(QSPI_HandleTypeDef *hqspi)
{
    assert(hqspi != NULL);
    hqspi->State = HAL_QSPI_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Command(QSPI_HandleTypeDef *hqspi, QSPI_CommandTypeDef *cmd, uint32_t Timeout)
{
    assert(hqspi != NULL && cmd != NULL && Timeout > 0U);
    ++qspi_cmd_count;
    if (fail_cmd) {
        return HAL_ERROR;
    }
    qspi_pending_inst = cmd->Instruction;
    qspi_pending_addr = cmd->Address;
    qspi_pending_len = cmd->NbData;
    if (cmd->Instruction == 0x06U) {
        qspi_wel = true;
    } else if (cmd->Instruction == 0x20U) {
        assert(qspi_wel);
        assert((cmd->Address & 0xFFFU) == 0U);
        assert(cmd->Address >= 0x00800000U && cmd->Address + 4096U <= 0x00A00000U);
        memset(sim_flash + cmd->Address, 0xFF, 4096U);
        qspi_wel = false;
    } else if (cmd->Instruction == 0x02U) {
        assert(qspi_wel);
        assert(cmd->Address >= 0x00800000U && cmd->Address + cmd->NbData <= 0x00A00000U);
        assert((cmd->Address & 0xFFU) + cmd->NbData <= 256U);
    } else if (cmd->Instruction == 0x03U) {
        assert(cmd->Address >= 0x00800000U && cmd->Address + cmd->NbData <= 0x00A00000U);
    } else if (cmd->Instruction == 0x66U || cmd->Instruction == 0x99U || cmd->Instruction == 0x05U) {
        /* reset enable, reset memory, read status register */
    } else {
        assert(0 && "Unexpected QSPI instruction");
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Transmit(QSPI_HandleTypeDef *hqspi, uint8_t *pData, uint32_t Timeout)
{
    uint32_t i;
    assert(hqspi != NULL && pData != NULL && Timeout > 0U && qspi_pending_inst == 0x02U);
    for (i = 0U; i < qspi_pending_len; ++i) {
        sim_flash[qspi_pending_addr + i] &= pData[i];
    }
    qspi_wel = false;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Receive(QSPI_HandleTypeDef *hqspi, uint8_t *pData, uint32_t Timeout)
{
    assert(hqspi != NULL && pData != NULL && Timeout > 0U);
    if (qspi_pending_inst == 0x05U) {
        if (sim_wip_polls > 0U) {
            --sim_wip_polls;
            sim_ticks += sim_wip_step_ms;
            pData[0] = 0x01U;
        } else {
            pData[0] = 0x00U;
        }
        return HAL_OK;
    }
    assert(qspi_pending_inst == 0x03U);
    memcpy(pData, sim_flash + qspi_pending_addr, qspi_pending_len);
    return HAL_OK;
}

int main(void)
{
    uint8_t tx[300];
    uint8_t rx[300];
    const SbsfuVersionIo *meta;
    size_t i;

    memset(sim_flash, 0xFF, sizeof sim_flash);
    memset(sim_flash, 0xA5, 0x00800000U); /* sentinel font partition */
    memset(sim_flash + 0x00FFE000U, 0x5A, 0x2000U); /* sentinel settings journal */
    sim_ticks = 0U;
    qspi_cmd_count = 0U;
    qspi_wel = false;
    sim_wip_polls = 0U;
    sim_wip_step_ms = 5U;
    fail_cmd = false;
    deinit_calls = 0U;

    assert(sbsfu_qspi_init());
    assert(last_prescaler == 5U); /* 216 MHz / 6 = 36 MHz <= 50 MHz */
    meta = sbsfu_qspi_meta_io();
    assert(meta != NULL && meta->read != NULL && meta->write != NULL && meta->erase != NULL);

    /* 1. Download APIs MUST reject fonts, settings, metadata, unallocated, and integer overflows with 0 QSPI cmds */
    qspi_cmd_count = 0U;
    assert(!sbsfu_qspi_download_erase(0x00000000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x007FF000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x008C1000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x009FD000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x009FE000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x00FFE000U, 4096U));
    assert(!sbsfu_qspi_download_erase(0x00800000U, 0U));
    assert(!sbsfu_qspi_download_erase(0x00800000U, UINT32_MAX));
    assert(!sbsfu_qspi_download_write(0x00000000U, tx, 16U));
    assert(!sbsfu_qspi_download_write(0x008C0FF0U, tx, 32U));
    assert(!sbsfu_qspi_download_write(0x009FE000U, tx, 16U));
    assert(!sbsfu_qspi_download_write(0x00FFE000U, tx, 16U));
    assert(!sbsfu_qspi_download_write(0x00800000U, tx, SIZE_MAX));
    assert(!sbsfu_qspi_download_read(0x00000000U, rx, 16U));
    assert(!sbsfu_qspi_download_read(0x009FE000U, rx, 16U));
    assert(!sbsfu_qspi_download_read(0x00FFE000U, rx, 16U));
    assert(!sbsfu_qspi_download_read(UINT32_MAX, rx, 1U));
    assert(qspi_cmd_count == 0U);

    /* 2. Metadata IO MUST reject fonts, settings, download erase/write, and overflows with 0 QSPI cmds */
    assert(!meta->erase(meta->context, 0x00000000U));
    assert(!meta->erase(meta->context, 0x00800000U));
    assert(!meta->erase(meta->context, 0x008C0000U));
    assert(!meta->erase(meta->context, 0x009FC000U));
    assert(!meta->erase(meta->context, 0x00A00000U));
    assert(!meta->erase(meta->context, 0x00FFE000U));
    assert(!meta->erase(meta->context, 0x009FE800U)); /* unaligned */
    assert(!meta->write(meta->context, 0x00000000U, tx, 16U));
    assert(!meta->write(meta->context, 0x00800000U, tx, 16U));
    assert(!meta->write(meta->context, 0x009FCFF0U, tx, 32U));
    assert(!meta->write(meta->context, 0x009FFFF0U, tx, 32U));
    assert(!meta->write(meta->context, 0x00FFE000U, tx, 16U));
    assert(!meta->write(meta->context, 0x009FE000U, tx, SIZE_MAX));
    assert(!meta->read(meta->context, 0x00000000U, rx, 16U));
    assert(!meta->read(meta->context, 0x00800400U, rx, 16U)); /* past download header */
    assert(!meta->read(meta->context, 0x00FFE000U, rx, 16U));
    assert(qspi_cmd_count == 0U);

    /* 3. Valid cross-page download erase/write/read and compare */
    for (i = 0U; i < sizeof tx; ++i) { tx[i] = (uint8_t)(i ^ 0x5CU); }
    assert(sbsfu_qspi_download_erase(0x00800000U, 4096U));
    assert(sbsfu_qspi_download_compare(0x00800000U, 0x00000000U, 0xFFFFFFFFU, 4096U));
    assert(sbsfu_qspi_download_write(0x00800080U, tx, sizeof tx));
    assert(!sbsfu_qspi_download_compare(0x00800000U, 0x00000000U, 0xFFFFFFFFU, 4096U));
    memset(rx, 0, sizeof rx);
    assert(sbsfu_qspi_download_read(0x00800080U, rx, sizeof rx));
    assert(memcmp(tx, rx, sizeof tx) == 0);
    /* Metadata IO may read download header at 0x00800000..0x008003FF for receipt verification */
    memset(rx, 0, sizeof rx);
    assert(meta->read(meta->context, 0x00800080U, rx, 64U));
    assert(memcmp(tx, rx, 64U) == 0);

    /* 4. Valid metadata erase/write/read across 0x009FD000..0x009FFFFF */
    assert(meta->erase(meta->context, 0x009FE000U));
    assert(meta->write(meta->context, 0x009FE000U, tx, 40U));
    memset(rx, 0, sizeof rx);
    assert(meta->read(meta->context, 0x009FE000U, rx, 40U));
    assert(memcmp(tx, rx, 40U) == 0);

    /* 5. WIP timeout fails cleanly */
    sim_wip_polls = 200U;
    sim_wip_step_ms = 20U;
    assert(!meta->erase(meta->context, 0x009FF000U));
    sim_wip_polls = 0U;

    /* 6. Fonts and settings sentinels remain completely untouched */
    for (i = 0U; i < 0x00800000U; i += 4096U) { assert(sim_flash[i] == 0xA5U); }
    for (i = 0x00FFE000U; i < 0x01000000U; ++i) { assert(sim_flash[i] == 0x5AU); }

    /* 7. Clean deinit */
    sbsfu_qspi_deinit();
    assert(deinit_calls >= 2U); /* once inside init reset, once on deinit */
    puts("PASS: standalone boot QSPI bounds, 36 MHz indirect JEDEC ops, font/settings protection and deinit");
    return 0;
}
