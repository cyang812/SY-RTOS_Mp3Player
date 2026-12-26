#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <bcrypt.h>
#include "sbsfu_fixture.h"
#include "sfu_fwimg_internal.h"
#include "sfu_fwimg_services.h"
#include "sfu_low_level_flash.h"
#include "se_interface_bootloader.h"
#include "sfu_error.h"

#pragma comment(lib, "bcrypt.lib")

#define TEST_DOWNLOAD UINT32_C(0x30000000)
#define PAYLOAD_BYTES 4096U

const uint32_t SlotStartAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE, 0U, 0U, TEST_DOWNLOAD, 0U, 0U, 0U};
const uint32_t SlotEndAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE + SBSFU_ACTIVE_BYTES - 1U,
                                      0U, 0U, TEST_DOWNLOAD + SBSFU_DOWNLOAD_BYTES - 1U, 0U, 0U, 0U};
const uint32_t SlotHeaderAdd[NB_SLOTS] = {0U, SBSFU_ACTIVE_BASE, 0U, 0U, TEST_DOWNLOAD, 0U, 0U, 0U};
SE_FwRawHeaderTypeDef fw_image_header_validated;
SE_FwRawHeaderTypeDef fw_image_header_to_test;
SFU_IMG_StatusTypeDef SFU_IMG_Status;
uint32_t SFU_IMG_Line;

static SbsfuTestFlash flash;
static uint8_t *active;
static uint8_t *download;
static bool header_auth_ok;
static bool fail_copy;
static bool corrupt_copy;
static unsigned fail_meta_write_at;
static unsigned active_erases;
static unsigned candidate_erases;
static unsigned candidate_authentications;
static unsigned active_authentications;
static uint8_t auth_bytes[PAYLOAD_BYTES];
static size_t auth_count;
static uintptr_t auth_source;
static bool authenticating;
static SFU_EXCPT_IdTypeDef last_exception;

static bool meta_write_hook(void *context, uint32_t offset, const uint8_t *data, size_t bytes)
{
    SbsfuVersionIo base = sbsfu_test_io(&flash);
    if (fail_meta_write_at != 0U && flash.writes + 1U == fail_meta_write_at) {
        ++flash.writes;
        return false;
    }
    return base.write(context, offset, data, bytes);
}

static SbsfuVersionIo install_meta_io(void)
{
    SbsfuVersionIo io = sbsfu_test_io(&flash);
    io.write = meta_write_hook;
    return io;
}

static void hash(const uint8_t *data, size_t bytes, uint8_t output[32])
{
    assert(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0U, (PUCHAR)data,
                      (ULONG)bytes, output, 32U) == 0);
}

void test_sbsfu_trace(const char *format, ...)
{
    (void)format;
}

void SFU_EXCPT_SetError(SFU_EXCPT_IdTypeDef error)
{
    last_exception = error;
}

SFU_ErrorStatus SFU_LL_SECU_IWDG_Refresh(void)
{
    return SFU_SUCCESS;
}

static bool range(uintptr_t pointer, uint32_t base, uint32_t bytes, size_t length)
{
    return pointer >= base && pointer < base + bytes && length <= base + bytes - pointer;
}

SFU_ErrorStatus SFU_LL_FLASH_Read(uint8_t *destination, const uint8_t *source, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)source;
    assert(range(address, SBSFU_ACTIVE_BASE, SBSFU_ACTIVE_BYTES, bytes) ||
           range(address, TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES, bytes));
    if (authenticating && auth_count == 0U) { auth_source = address; }
    memcpy(destination, source, bytes);
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_Write(SFU_FLASH_StatusTypeDef *status, uint8_t *destination,
                                   const uint8_t *source, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)destination;
    uint32_t i;
    assert(range(address, SBSFU_ACTIVE_BASE, SBSFU_ACTIVE_BYTES, bytes) ||
           range(address, TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES, bytes));
    if (fail_copy && address >= SBSFU_VECTOR_BASE && address < SBSFU_ACTIVE_BASE + SBSFU_ACTIVE_BYTES) {
        *status = SFU_FLASH_ERR_WRITING;
        return SFU_ERROR;
    }
    for (i = 0U; i < bytes; ++i) { destination[i] &= source[i]; }
    if (corrupt_copy && address == SBSFU_VECTOR_BASE) { destination[9] ^= 1U; }
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

static uint16_t expected_floor_on_erase = 8U;

SFU_ErrorStatus SFU_LL_FLASH_Erase_Size(SFU_FLASH_StatusTypeDef *status, uint8_t *start, uint32_t bytes)
{
    uintptr_t address = (uintptr_t)start;
    if (range(address, SBSFU_ACTIVE_BASE, SBSFU_ACTIVE_BYTES, bytes)) {
        assert(sbsfu_versions.ready && sbsfu_versions.pending &&
               sbsfu_versions.minimum_version == expected_floor_on_erase);
        assert(candidate_authentications != 0U);
        ++active_erases;
    } else {
        assert(range(address, TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES, bytes));
        if (address == TEST_DOWNLOAD && bytes == SBSFU_DOWNLOAD_BYTES) {
            assert(active_authentications != 0U);
            assert(!sbsfu_versions.pending);
            ++candidate_erases;
        }
    }
    memset(start, 0xFF, bytes);
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

SFU_ErrorStatus VerifyHeaderSignature(SE_FwRawHeaderTypeDef *header)
{
    return header_auth_ok && memcmp(header->SFUMagic, "SFU1", 4U) == 0 ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus ParseFWInfo(SE_FwRawHeaderTypeDef *header, uint8_t *bytes)
{
    memcpy(header, bytes, sizeof *header);
    return SFU_SUCCESS;
}

SFU_ErrorStatus CheckAndGetFWHeader(uint32_t slot, SE_FwRawHeaderTypeDef *header)
{
    memcpy(header, (const void *)(uintptr_t)SlotHeaderAdd[slot], sizeof *header);
    return VerifyHeaderSignature(header);
}

uint32_t SFU_IMG_GetFwImageSlot(SE_FwRawHeaderTypeDef *header)
{
    return memcmp(header->SFUMagic, "SFU1", 4U) == 0 ? SLOT_ACTIVE_1 : SLOT_INACTIVE;
}

uint16_t SFU_IMG_GetActiveFwVersion(uint32_t slot)
{
    SE_FwRawHeaderTypeDef header;
    return CheckAndGetFWHeader(slot, &header) == SFU_SUCCESS ? header.FwVersion : 0U;
}

SFU_ErrorStatus SFU_IMG_CheckFwVersion(uint32_t slot, uint16_t current, uint16_t candidate)
{
    return slot == SLOT_ACTIVE_1 ? sbsfu_update_check_version(current, candidate) : SFU_ERROR;
}

SFU_ErrorStatus MemoryCompare(uint8_t *left, uint8_t *right, uint32_t bytes)
{
    return memcmp(left, right, bytes) == 0 ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus VerifySlot(uint8_t *start, uint32_t bytes, uint32_t payload)
{
    uint32_t i;
    assert(payload <= bytes - SBSFU_IMAGE_OFFSET);
    for (i = SBSFU_IMAGE_OFFSET + payload; i < bytes; ++i) {
        if (start[i] != 0xFFU) { return SFU_ERROR; }
    }
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_IMG_Validation(uint32_t slot, SE_FwRawHeaderTypeDef *header)
{
    SFU_FLASH_StatusTypeDef status;
    return SFU_LL_FLASH_Write(&status, (uint8_t *)(uintptr_t)SlotHeaderAdd[slot],
                               (const uint8_t *)header, SE_FW_AUTH_LEN + SE_FW_HEADER_SIGN_LEN);
}

SE_ErrorStatus SE_Decrypt_Init(SE_StatusTypeDef *status, SE_FwRawHeaderTypeDef *header, uint32_t type)
{
    (void)header;
    (void)type;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_Decrypt_Append(SE_StatusTypeDef *status, const uint8_t *input, int32_t bytes,
                                 uint8_t *output, int32_t *output_bytes)
{
    memcpy(output, input, (size_t)bytes);
    *output_bytes = bytes;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_Decrypt_Finish(SE_StatusTypeDef *status, uint8_t *output, int32_t *bytes)
{
    (void)output;
    *bytes = 0;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_AuthenticateFW_Init(SE_StatusTypeDef *status, SE_FwRawHeaderTypeDef *header, uint32_t type)
{
    (void)header;
    (void)type;
    authenticating = true;
    auth_count = 0U;
    auth_source = 0U;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_AuthenticateFW_Append(SE_StatusTypeDef *status, const uint8_t *input, int32_t bytes,
                                        uint8_t *output, int32_t *output_bytes)
{
    (void)output;
    assert(bytes >= 0 && (size_t)bytes <= sizeof auth_bytes - auth_count);
    memcpy(auth_bytes + auth_count, input, (size_t)bytes);
    auth_count += (size_t)bytes;
    *output_bytes = bytes;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_AuthenticateFW_Finish(SE_StatusTypeDef *status, uint8_t *output, int32_t *bytes)
{
    assert(*bytes >= 32);
    hash(auth_bytes, auth_count, output);
    *bytes = 32;
    *status = SE_OK;
    authenticating = false;
    if (auth_source == TEST_DOWNLOAD + SBSFU_IMAGE_OFFSET) { ++candidate_authentications; }
    if (auth_source == SBSFU_VECTOR_BASE) { ++active_authentications; }
    return SE_SUCCESS;
}

static void prepare_ver(bool empty_active, uint16_t candidate_version, uint32_t sp, uint32_t pc)
{
    SE_FwRawHeaderTypeDef old;
    SbsfuVersionIo io;
    uint32_t vectors[2] = {sp, pc};
    size_t i;
    sbsfu_test_flash_init(&flash, download);
    memset(active, 0xFF, SBSFU_ACTIVE_BYTES);
    header_auth_ok = true;
    fail_copy = false;
    corrupt_copy = false;
    fail_meta_write_at = 0U;
    expected_floor_on_erase = candidate_version;
    active_erases = candidate_erases = candidate_authentications = active_authentications = 0U;
    last_exception = SFU_EXCPT_NONE;
    authenticating = false;
    fw_image_header_to_test = sbsfu_test_header(candidate_version, PAYLOAD_BYTES);
    for (i = 0U; i < PAYLOAD_BYTES; ++i) { download[SBSFU_IMAGE_OFFSET + i] = (uint8_t)i; }
    memcpy(download + SBSFU_IMAGE_OFFSET, vectors, sizeof vectors);
    hash(download + SBSFU_IMAGE_OFFSET, PAYLOAD_BYTES, fw_image_header_to_test.FwTag);
    memcpy(fw_image_header_to_test.PartialFwTag, fw_image_header_to_test.FwTag, SE_TAG_LEN);
    memcpy(download, &fw_image_header_to_test, sizeof fw_image_header_to_test);
    old = sbsfu_test_header(7U, PAYLOAD_BYTES);
    if (!empty_active) { memcpy(active, &old, sizeof old); }
    io = install_meta_io();
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    if (candidate_version >= 7U) {
        assert(sbsfu_update_begin_receive(&fw_image_header_to_test, PAYLOAD_BYTES + SBSFU_IMAGE_OFFSET) == SFU_SUCCESS);
        assert(sbsfu_update_receive_bytes(PAYLOAD_BYTES + SBSFU_IMAGE_OFFSET) == SFU_SUCCESS);
        assert(sbsfu_update_end_receive() == SFU_SUCCESS);
    }
}

static void prepare(bool empty_active)
{
    prepare_ver(empty_active, 8U, 0x20010000U, 0x08040409U);
}

int main(void)
{
    uint32_t dwl, resume, rollback;
    SbsfuVersionIo io;
    _set_error_mode(_OUT_TO_STDERR);
    setvbuf(stdout, NULL, _IONBF, 0);
    active = VirtualAlloc((void *)(uintptr_t)SBSFU_ACTIVE_BASE, SBSFU_ACTIVE_BYTES,
                           MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    download = VirtualAlloc((void *)(uintptr_t)TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES,
                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(active == (void *)(uintptr_t)SBSFU_ACTIVE_BASE && download == (void *)(uintptr_t)TEST_DOWNLOAD);

    /* 1. Nominal upgrade v7 -> v8 */
    prepare(false);
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_SUCCESS);
    assert(active_erases != 0U && candidate_erases == 1U);
    assert(sbsfu_versions.minimum_version == 8U && !sbsfu_versions.pending);

    /* 2. Same-version recovery v7 -> v7 */
    prepare_ver(false, 7U, 0x20010000U, 0x08040409U);
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_SUCCESS);
    assert(active_erases != 0U && candidate_erases == 1U);
    assert(sbsfu_versions.minimum_version == 7U && !sbsfu_versions.pending);

    /* 3. Tampered payload rejected before floor commit or active erase */
    prepare(false);
    download[SBSFU_IMAGE_OFFSET + 100U] ^= 1U;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U && sbsfu_versions.minimum_version == 7U);
    assert(SFU_IMG_CheckPendingInstallation(&dwl, &resume, &rollback) == SFU_IMG_NO_FWUPDATE);

    /* 4. Unauthenticated header rejected before floor commit or active erase */
    prepare(false);
    header_auth_ok = false;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U && sbsfu_versions.minimum_version == 7U);

    /* 5. Invalid vector table (bad SP / non-Thumb PC) rejected before floor commit or active erase */
    prepare_ver(false, 8U, 0x20000000U, 0x08040409U);
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U && sbsfu_versions.minimum_version == 7U);
    prepare_ver(false, 8U, 0x20010000U, 0x08040408U);
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U && sbsfu_versions.minimum_version == 7U);

    /* 6. Additional non-erased byte past payload rejected before floor commit or active erase */
    prepare(false);
    download[SBSFU_IMAGE_OFFSET + PAYLOAD_BYTES + 16U] = 0xAAU;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U && sbsfu_versions.minimum_version == 7U && last_exception == SFU_EXCPT_ADDITIONAL_CODE_ERR);

    /* 7. Floor IO error prevents active-slot erase */
    prepare(false);
    flash.fail_write = true;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases == 0U);

    /* 8. Power cut during active copy with empty active header -> resumes with floor 8 */
    prepare(true);
    fail_copy = true;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(candidate_erases == 0U && sbsfu_versions.pending);
    io = install_meta_io();
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(SFU_IMG_CheckPendingInstallation(&dwl, &resume, &rollback) == SFU_IMG_FWUPDATE_STOPPED);
    assert(dwl == SLOT_DWL_1 && resume == SLOT_ACTIVE_1 && rollback == SLOT_INACTIVE);
    candidate_authentications = 0U;
    fail_copy = false;
    assert(SFU_IMG_TriggerResumeInstallation(resume, dwl) == SFU_SUCCESS);
    assert(candidate_authentications != 0U && candidate_erases == 1U);

    /* 9. Power cut AFTER copy completes, BEFORE completion metadata -> reconciles without re-erasing active */
    prepare(false);
    flash.writes = 0U;
    fail_meta_write_at = 4U;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(active_erases != 0U && candidate_erases == 0U);
    fail_meta_write_at = 0U;
    io = install_meta_io();
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(sbsfu_versions.pending && sbsfu_versions.minimum_version == 8U);
    assert(SFU_IMG_CheckPendingInstallation(&dwl, &resume, &rollback) == SFU_IMG_FWUPDATE_STOPPED);
    active_erases = 0U;
    active_authentications = 0U;
    assert(SFU_IMG_TriggerResumeInstallation(resume, dwl) == SFU_SUCCESS);
    assert(active_erases == 0U && active_authentications != 0U && candidate_erases == 1U);
    assert(!sbsfu_versions.pending && sbsfu_versions.minimum_version == 8U);

    /* 10. Resume rejects tampered candidate without lowering floor, then allows recovery >= 8 */
    prepare(false);
    fail_copy = true;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    io = install_meta_io();
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(SFU_IMG_CheckPendingInstallation(&dwl, &resume, &rollback) == SFU_IMG_FWUPDATE_STOPPED);
    fail_copy = false;
    download[SBSFU_IMAGE_OFFSET + 100U] ^= 1U;
    active_erases = 0U;
    assert(SFU_IMG_TriggerResumeInstallation(resume, dwl) == SFU_ERROR);
    assert(active_erases == 0U && candidate_erases == 0U && sbsfu_versions.minimum_version == 8U);
    assert(!sbsfu_update_retained());
    assert(sbsfu_update_check_version(0U, 7U) == SFU_ERROR);
    assert(sbsfu_update_check_version(0U, 8U) == SFU_SUCCESS);

    /* 11. Resume rejects extra non-erased byte between payload end and trailer start */
    prepare(false);
    fail_copy = true;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    io = install_meta_io();
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(SFU_IMG_CheckPendingInstallation(&dwl, &resume, &rollback) == SFU_IMG_FWUPDATE_STOPPED);
    fail_copy = false;
    download[SBSFU_IMAGE_OFFSET + PAYLOAD_BYTES + 32U] = 0x55U;
    active_erases = 0U;
    assert(SFU_IMG_TriggerResumeInstallation(resume, dwl) == SFU_ERROR);
    assert(active_erases == 0U && last_exception == SFU_EXCPT_ADDITIONAL_CODE_ERR);

    /* 12. Corrupted active copy fails installed verification -> candidate retained, floor stays pending */
    prepare(false);
    corrupt_copy = true;
    assert(SFU_IMG_TriggerImageInstallation(SLOT_DWL_1) == SFU_ERROR);
    assert(candidate_erases == 0U && sbsfu_versions.pending);

    assert(VirtualFree(active, 0U, MEM_RELEASE));
    assert(VirtualFree(download, 0U, MEM_RELEASE));
    puts("PASS: native no-swap authentication/accept/erase/verify ordering and retained-candidate recovery");
    return 0;
}
