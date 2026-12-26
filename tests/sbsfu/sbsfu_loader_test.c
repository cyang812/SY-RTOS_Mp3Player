#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "sbsfu_fixture.h"
#include "sfu_loader.h"
#include "sfu_com_loader.h"
#include "sfu_fwimg_regions.h"
#include "sfu_fwimg_services.h"
#include "sfu_new_image.h"
#include "sfu_low_level_flash.h"
#include "se_interface_bootloader.h"

#define TEST_DOWNLOAD UINT32_C(0x31000000)

const uint32_t SlotStartAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE, 0U, 0U, TEST_DOWNLOAD, 0U, 0U, 0U};
const uint32_t SlotEndAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE + SBSFU_ACTIVE_BYTES - 1U,
                                      0U, 0U, TEST_DOWNLOAD + SBSFU_DOWNLOAD_BYTES - 1U, 0U, 0U, 0U};
const uint32_t SlotHeaderAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE, 0U, 0U, TEST_DOWNLOAD, 0U, 0U, 0U};

static SbsfuTestFlash flash;
static uint8_t *download;
static bool header_sig_ok;
static uint16_t active_ver;
static unsigned dwl_erases;
static unsigned dwl_writes;
static uint8_t sim_file[8192];
static uint32_t sim_advertised_size;
static uint32_t sim_send_bytes;
static bool sim_abort_midway;

void test_sbsfu_trace(const char *format, ...)
{
    (void)format;
}

void HAL_Delay(uint32_t ms)
{
    (void)ms;
}

SFU_ErrorStatus SFU_LL_SECU_IWDG_Refresh(void)
{
    return SFU_SUCCESS;
}

void SFU_IMG_GetDownloadAreaInfo(uint32_t DwlSlot, SFU_FwImageFlashTypeDef *pArea)
{
    assert(DwlSlot == SLOT_DWL_1);
    pArea->DownloadAddr = SlotStartAdd[DwlSlot];
    pArea->MaxSizeInBytes = SLOT_SIZE(DwlSlot);
    pArea->ImageOffsetInBytes = SFU_IMG_IMAGE_OFFSET;
}

uint32_t SFU_IMG_GetFwImageSlot(SE_FwRawHeaderTypeDef *header)
{
    return memcmp(header->SFUMagic, "SFU1", 4U) == 0 ? SLOT_ACTIVE_1 : SLOT_INACTIVE;
}

uint16_t SFU_IMG_GetActiveFwVersion(uint32_t slot)
{
    return slot == SLOT_ACTIVE_1 ? active_ver : 0U;
}

SFU_ErrorStatus SFU_IMG_CheckFwVersion(uint32_t slot, uint16_t current, uint16_t candidate)
{
    return slot == SLOT_ACTIVE_1 ? sbsfu_update_check_version(current, candidate) : SFU_ERROR;
}

SE_ErrorStatus SE_VerifyHeaderSignature(SE_StatusTypeDef *status, SE_FwRawHeaderTypeDef *header)
{
    (void)header;
    *status = header_sig_ok ? SE_OK : SE_SIGNATURE_ERR;
    return header_sig_ok ? SE_SUCCESS : SE_ERROR;
}

SFU_ErrorStatus SFU_LL_FLASH_Erase_Size(SFU_FLASH_StatusTypeDef *status, uint8_t *start, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)start;
    assert(address == TEST_DOWNLOAD && bytes == SBSFU_DOWNLOAD_BYTES);
    ++dwl_erases;
    memset(download, 0xFF, bytes);
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_Write(SFU_FLASH_StatusTypeDef *status, uint8_t *destination,
                                   const uint8_t *source, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)destination;
    uint32_t i;
    assert(address >= TEST_DOWNLOAD && address < TEST_DOWNLOAD + SBSFU_DOWNLOAD_BYTES);
    assert(bytes <= TEST_DOWNLOAD + SBSFU_DOWNLOAD_BYTES - address);
    ++dwl_writes;
    for (i = 0U; i < bytes; ++i) {
        destination[i] &= source[i];
    }
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_COM_YMODEM_Receive(SFU_COM_YMODEM_StatusTypeDef *status, uint32_t *size)
{
    uint32_t offset = 0U;
    uint8_t packet[1024];
    *status = SFU_COM_YMODEM_OK;
    *size = 0U;
    if (SFU_COM_YMODEM_HeaderPktRxCpltCallback(sim_advertised_size) != SFU_SUCCESS) {
        *status = SFU_COM_YMODEM_ABORT;
        return SFU_ERROR;
    }
    while (offset < sim_send_bytes) {
        uint32_t chunk = (sim_send_bytes - offset >= 1024U) ? 1024U : (sim_send_bytes - offset);
        memset(packet, 0x1A, sizeof packet);
        memcpy(packet, sim_file + offset, chunk);
        if (SFU_COM_YMODEM_DataPktRxCpltCallback(packet, sizeof packet) != SFU_SUCCESS) {
            *status = SFU_COM_YMODEM_DATA;
            return SFU_ERROR;
        }
        offset += chunk;
        if (sim_abort_midway && offset >= 2048U) {
            *status = SFU_COM_YMODEM_ABORT;
            return SFU_ERROR;
        }
    }
    *size = sim_advertised_size;
    return SFU_SUCCESS;
}

static void reset_case(uint16_t version, uint32_t payload_bytes)
{
    SE_FwRawHeaderTypeDef header = sbsfu_test_header(version, payload_bytes);
    SbsfuVersionIo io;
    sbsfu_test_flash_init(&flash, download);
    header_sig_ok = true;
    active_ver = 7U;
    dwl_erases = 0U;
    dwl_writes = 0U;
    sim_abort_midway = false;
    memset(sim_file, 0xFF, sizeof sim_file);
    memcpy(sim_file, &header, sizeof header);
    memset(sim_file + SBSFU_IMAGE_OFFSET, 0x42, payload_bytes);
    sim_advertised_size = SBSFU_IMAGE_OFFSET + payload_bytes;
    sim_send_bytes = sim_advertised_size;
    io = sbsfu_test_io(&flash);
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(SFU_LOADER_Init() == SFU_SUCCESS);
}

int main(void)
{
    SFU_LOADER_StatusTypeDef loader_status;
    uint32_t dwl_slot;
    uint32_t rx_size;
    SE_FwRawHeaderTypeDef header;

    _set_error_mode(_OUT_TO_STDERR);
    download = VirtualAlloc((void *)(uintptr_t)TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES,
                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(download == (void *)(uintptr_t)TEST_DOWNLOAD);

    /* 1. Oversized advertised Ymodem file is rejected in HeaderPkt callback before any flash erase */
    reset_case(8U, 2048U);
    sim_advertised_size = SBSFU_ACTIVE_BYTES + 1U;
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    assert(dwl_erases == 0U && dwl_writes == 0U);

    /* 2. Advertised size mismatch vs header FwSize is rejected without erasing download slot */
    reset_case(8U, 2048U);
    sim_advertised_size = SBSFU_IMAGE_OFFSET + 2048U + 16U;
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    assert(dwl_erases == 0U);

    /* 3. Unauthenticated header rejected before erasing download slot */
    reset_case(8U, 2048U);
    header_sig_ok = false;
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    assert(loader_status == SFU_LOADER_ERR_AUTH_FAILED && dwl_erases == 0U);

    /* 4. Lower version rejected before erasing download slot */
    reset_case(6U, 2048U);
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    assert(loader_status == SFU_LOADER_ERR_FW_VERSION && dwl_erases == 0U);

    /* 5. Interrupted transfer MUST NOT leave a valid complete-reception receipt */
    reset_case(8U, 3072U);
    sim_abort_midway = true;
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    memcpy(&header, sim_file, sizeof header);
    assert(sbsfu_update_receipt_matches(&header) == SFU_ERROR);

    /* 6. Complete valid transfer writes durable receipt matching downloaded header */
    reset_case(8U, 2049U); /* intentionally non-4-byte-aligned tail to test exact byte accounting */
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_SUCCESS);
    assert(loader_status == SFU_LOADER_OK && dwl_slot == SLOT_DWL_1);
    memcpy(&header, sim_file, sizeof header);
    assert(sbsfu_update_receipt_matches(&header) == SFU_SUCCESS);

    /* 7. Valid retained pending-install candidate MUST NOT be erased by loader */
    reset_case(8U, 2048U);
    memcpy(&header, sim_file, sizeof header);
    assert(sbsfu_update_accept(&header) == SFU_SUCCESS);
    assert(sbsfu_update_retained());
    assert(SFU_LOADER_DownloadNewUserFw(&loader_status, &dwl_slot, &rx_size) == SFU_ERROR);
    assert(dwl_erases == 0U && dwl_writes == 0U);

    assert(VirtualFree(download, 0U, MEM_RELEASE));
    puts("PASS: native Ymodem loader bounds, complete-reception receipt and retained-candidate protection");
    return 0;
}
