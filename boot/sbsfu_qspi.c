#include "sbsfu_qspi.h"
#include <string.h>
#include "stm32f7xx_hal.h"

#define SBSFU_QSPI_PAGE_BYTES       256U
#define SBSFU_QSPI_SUBSECTOR_BYTES  4096U
#define SBSFU_QSPI_PRESCALER        5U   /* 216 MHz / (5 + 1) = 36 MHz <= 50 MHz for 1-line JEDEC */
#define SBSFU_QSPI_FLASH_SIZE_BITS  23U  /* 2^(23 + 1) = 16 MiB (N25Q128A / MT25QL128) */
#define SBSFU_QSPI_CMD_TIMEOUT_MS   200U
#define SBSFU_QSPI_PROG_TIMEOUT_MS  200U
#define SBSFU_QSPI_ERASE_TIMEOUT_MS 1000U

#define JEDEC_CMD_RESET_ENABLE      0x66U
#define JEDEC_CMD_RESET_MEMORY      0x99U
#define JEDEC_CMD_WRITE_ENABLE      0x06U
#define JEDEC_CMD_PAGE_PROGRAM      0x02U
#define JEDEC_CMD_READ_DATA         0x03U
#define JEDEC_CMD_READ_STATUS_REG   0x05U
#define JEDEC_CMD_SUBSECTOR_ERASE   0x20U
#define JEDEC_SR_WIP                0x01U

#define SBSFU_META_BASE             SBSFU_RECEIPT_QSPI_OFFSET
#define SBSFU_META_END              (SBSFU_VERSION_QSPI_OFFSET + 2U * SBSFU_VERSION_SECTOR_BYTES)

static QSPI_HandleTypeDef boot_qspi;
static bool qspi_ready;

static bool span_inside(uint32_t offset, size_t bytes, uint32_t base, uint32_t end)
{
    return bytes != 0U &&
           offset >= base &&
           offset < end &&
           bytes <= (size_t)(end - offset);
}

static bool download_span_valid(uint32_t offset, size_t bytes)
{
    return span_inside(offset, bytes, SBSFU_DOWNLOAD_QSPI_OFFSET,
                       SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES);
}

static bool meta_write_span_valid(uint32_t offset, size_t bytes)
{
    return span_inside(offset, bytes, SBSFU_META_BASE, SBSFU_META_END);
}

static bool meta_read_span_valid(uint32_t offset, size_t bytes)
{
    return span_inside(offset, bytes, SBSFU_META_BASE, SBSFU_META_END) ||
           span_inside(offset, bytes, SBSFU_DOWNLOAD_QSPI_OFFSET,
                       SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_IMAGE_OFFSET);
}

static void init_cmd(QSPI_CommandTypeDef *cmd, uint32_t instruction)
{
    memset(cmd, 0, sizeof *cmd);
    cmd->InstructionMode = QSPI_INSTRUCTION_1_LINE;
    cmd->Instruction = instruction;
    cmd->AddressMode = QSPI_ADDRESS_NONE;
    cmd->AlternateByteMode = QSPI_ALTERNATE_BYTES_NONE;
    cmd->DataMode = QSPI_DATA_NONE;
    cmd->DummyCycles = 0U;
    cmd->DdrMode = QSPI_DDR_MODE_DISABLE;
    cmd->DdrHoldHalfCycle = QSPI_DDR_HHC_ANALOG_DELAY;
    cmd->SIOOMode = QSPI_SIOO_INST_EVERY_CMD;
}

static bool wait_wip_clear(uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();
    for (;;) {
        QSPI_CommandTypeDef cmd;
        uint8_t status = JEDEC_SR_WIP;
        bool expired = (uint32_t)(HAL_GetTick() - start) >= timeout_ms;
        init_cmd(&cmd, JEDEC_CMD_READ_STATUS_REG);
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = 1U;
        if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Receive(&boot_qspi, &status, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
            return false;
        }
        if ((status & JEDEC_SR_WIP) == 0U) {
            return true;
        }
        if (expired) {
            return false;
        }
    }
}

static bool write_enable(void)
{
    QSPI_CommandTypeDef cmd;
    init_cmd(&cmd, JEDEC_CMD_WRITE_ENABLE);
    return HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) == HAL_OK;
}

static bool raw_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    uint32_t addr = offset;
    uint8_t *cursor = data;
    size_t remaining = bytes;
    while (remaining > 0U) {
        QSPI_CommandTypeDef cmd;
        uint32_t chunk = remaining > 4096U ? 4096U : (uint32_t)remaining;
        init_cmd(&cmd, JEDEC_CMD_READ_DATA);
        cmd.AddressMode = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize = QSPI_ADDRESS_24_BITS;
        cmd.Address = addr;
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = chunk;
        if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Receive(&boot_qspi, cursor, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
            return false;
        }
        addr += chunk;
        cursor += chunk;
        remaining -= chunk;
    }
    return true;
}

static bool raw_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    uint32_t addr = offset;
    const uint8_t *cursor = data;
    size_t remaining = bytes;
    while (remaining > 0U) {
        QSPI_CommandTypeDef cmd;
        uint32_t page_rem = SBSFU_QSPI_PAGE_BYTES - (addr & (SBSFU_QSPI_PAGE_BYTES - 1U));
        uint32_t chunk = remaining < (size_t)page_rem ? (uint32_t)remaining : page_rem;
        if (!write_enable()) {
            return false;
        }
        init_cmd(&cmd, JEDEC_CMD_PAGE_PROGRAM);
        cmd.AddressMode = QSPI_ADDRESS_1_LINE;
        cmd.AddressSize = QSPI_ADDRESS_24_BITS;
        cmd.Address = addr;
        cmd.DataMode = QSPI_DATA_1_LINE;
        cmd.NbData = chunk;
        if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            HAL_QSPI_Transmit(&boot_qspi, (uint8_t *)(uintptr_t)cursor, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK ||
            !wait_wip_clear(SBSFU_QSPI_PROG_TIMEOUT_MS)) {
            return false;
        }
        addr += chunk;
        cursor += chunk;
        remaining -= chunk;
    }
    return true;
}

static bool raw_erase_4k(uint32_t offset)
{
    QSPI_CommandTypeDef cmd;
    if ((offset & (SBSFU_QSPI_SUBSECTOR_BYTES - 1U)) != 0U) {
        return false;
    }
    if (!write_enable()) {
        return false;
    }
    init_cmd(&cmd, JEDEC_CMD_SUBSECTOR_ERASE);
    cmd.AddressMode = QSPI_ADDRESS_1_LINE;
    cmd.AddressSize = QSPI_ADDRESS_24_BITS;
    cmd.Address = offset;
    if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
        return false;
    }
    return wait_wip_clear(SBSFU_QSPI_ERASE_TIMEOUT_MS);
}

static void qspi_gpio_init(void)
{
    GPIO_InitTypeDef gpio = {0};
    __HAL_RCC_QSPI_CLK_ENABLE();
    __HAL_RCC_QSPI_FORCE_RESET();
    __HAL_RCC_QSPI_RELEASE_RESET();
    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();

    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;

    gpio.Pin = GPIO_PIN_6;
    gpio.Pull = GPIO_PULLUP;
    gpio.Alternate = GPIO_AF10_QUADSPI;
    HAL_GPIO_Init(GPIOB, &gpio);

    gpio.Pin = GPIO_PIN_2;
    gpio.Pull = GPIO_NOPULL;
    gpio.Alternate = GPIO_AF9_QUADSPI;
    HAL_GPIO_Init(GPIOB, &gpio);

    gpio.Pin = GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13;
    gpio.Alternate = GPIO_AF9_QUADSPI;
    HAL_GPIO_Init(GPIOD, &gpio);

    gpio.Pin = GPIO_PIN_2;
    gpio.Alternate = GPIO_AF9_QUADSPI;
    HAL_GPIO_Init(GPIOE, &gpio);
}

bool sbsfu_qspi_init(void)
{
    QSPI_CommandTypeDef cmd;
    qspi_ready = false;
    memset(&boot_qspi, 0, sizeof boot_qspi);
    boot_qspi.Instance = QUADSPI;
    if (HAL_QSPI_DeInit(&boot_qspi) != HAL_OK) {
        return false;
    }
    qspi_gpio_init();

    boot_qspi.Init.ClockPrescaler = SBSFU_QSPI_PRESCALER;
    boot_qspi.Init.FifoThreshold = 4U;
    boot_qspi.Init.SampleShifting = QSPI_SAMPLE_SHIFTING_HALFCYCLE;
    boot_qspi.Init.FlashSize = SBSFU_QSPI_FLASH_SIZE_BITS;
    boot_qspi.Init.ChipSelectHighTime = QSPI_CS_HIGH_TIME_6_CYCLE;
    boot_qspi.Init.ClockMode = QSPI_CLOCK_MODE_0;
    boot_qspi.Init.FlashID = QSPI_FLASH_ID_1;
    boot_qspi.Init.DualFlash = QSPI_DUALFLASH_DISABLE;
    if (HAL_QSPI_Init(&boot_qspi) != HAL_OK) {
        return false;
    }

    init_cmd(&cmd, JEDEC_CMD_RESET_ENABLE);
    if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
        return false;
    }
    init_cmd(&cmd, JEDEC_CMD_RESET_MEMORY);
    if (HAL_QSPI_Command(&boot_qspi, &cmd, SBSFU_QSPI_CMD_TIMEOUT_MS) != HAL_OK) {
        return false;
    }
    if (!wait_wip_clear(SBSFU_QSPI_CMD_TIMEOUT_MS)) {
        return false;
    }
    qspi_ready = true;
    return true;
}

void sbsfu_qspi_deinit(void)
{
    qspi_ready = false;
    if (boot_qspi.Instance != NULL) {
        (void)HAL_QSPI_Abort(&boot_qspi);
        (void)HAL_QSPI_DeInit(&boot_qspi);
    }
    HAL_GPIO_DeInit(GPIOB, GPIO_PIN_6 | GPIO_PIN_2);
    HAL_GPIO_DeInit(GPIOD, GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13);
    HAL_GPIO_DeInit(GPIOE, GPIO_PIN_2);
    __HAL_RCC_QSPI_FORCE_RESET();
    __HAL_RCC_QSPI_RELEASE_RESET();
    __HAL_RCC_QSPI_CLK_DISABLE();
}

bool sbsfu_qspi_download_read(uint32_t offset, uint8_t *data, size_t bytes)
{
    if (!qspi_ready || data == NULL || !download_span_valid(offset, bytes)) {
        return false;
    }
    return raw_read(offset, data, bytes);
}

bool sbsfu_qspi_download_write(uint32_t offset, const uint8_t *data, size_t bytes)
{
    if (!qspi_ready || data == NULL || !download_span_valid(offset, bytes)) {
        return false;
    }
    return raw_write(offset, data, bytes);
}

bool sbsfu_qspi_download_erase(uint32_t offset, uint32_t bytes)
{
    uint32_t start;
    uint32_t end;
    uint32_t cursor;
    if (!qspi_ready || !download_span_valid(offset, bytes)) {
        return false;
    }
    start = offset & ~(SBSFU_QSPI_SUBSECTOR_BYTES - 1U);
    end = offset + bytes;
    if (end > SBSFU_DOWNLOAD_QSPI_OFFSET + SBSFU_DOWNLOAD_BYTES) {
        return false;
    }
    for (cursor = start; cursor < end; cursor += SBSFU_QSPI_SUBSECTOR_BYTES) {
        if (!download_span_valid(cursor, SBSFU_QSPI_SUBSECTOR_BYTES) ||
            !raw_erase_4k(cursor)) {
            return false;
        }
    }
    return true;
}

bool sbsfu_qspi_download_compare(uint32_t offset, uint32_t pattern1, uint32_t pattern2, uint32_t bytes)
{
    uint32_t buffer[64];
    uint32_t cursor = offset;
    uint32_t remaining = bytes;
    if (!qspi_ready || (bytes & 3U) != 0U || !download_span_valid(offset, bytes)) {
        return false;
    }
    while (remaining > 0U) {
        uint32_t chunk = remaining > sizeof buffer ? (uint32_t)sizeof buffer : remaining;
        uint32_t words = chunk / 4U;
        uint32_t i;
        if (!raw_read(cursor, (uint8_t *)buffer, chunk)) {
            return false;
        }
        for (i = 0U; i < words; ++i) {
            if (buffer[i] != pattern1 && buffer[i] != pattern2) {
                return false;
            }
        }
        cursor += chunk;
        remaining -= chunk;
    }
    return true;
}

static bool meta_read(void *context, uint32_t offset, uint8_t *data, size_t bytes)
{
    (void)context;
    if (!qspi_ready || data == NULL || !meta_read_span_valid(offset, bytes)) {
        return false;
    }
    return raw_read(offset, data, bytes);
}

static bool meta_erase(void *context, uint32_t offset)
{
    (void)context;
    if (!qspi_ready ||
        (offset & (SBSFU_QSPI_SUBSECTOR_BYTES - 1U)) != 0U ||
        !meta_write_span_valid(offset, SBSFU_QSPI_SUBSECTOR_BYTES)) {
        return false;
    }
    return raw_erase_4k(offset);
}

static bool meta_write(void *context, uint32_t offset, const uint8_t *data, size_t bytes)
{
    (void)context;
    if (!qspi_ready || data == NULL || !meta_write_span_valid(offset, bytes)) {
        return false;
    }
    return raw_write(offset, data, bytes);
}

static const SbsfuVersionIo qspi_meta_ops = {
    NULL,
    meta_read,
    meta_erase,
    meta_write
};

const SbsfuVersionIo *sbsfu_qspi_meta_io(void)
{
    return &qspi_meta_ops;
}
