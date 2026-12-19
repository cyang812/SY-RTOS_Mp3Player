#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <bcrypt.h>
#include "sbsfu_fixture.h"
#include "sfu_fwimg_internal.h"
#include "sfu_fwimg_services.h"
#include "sfu_low_level_flash.h"
#include "sfu_mpu_isolation.h"
#include "sfu_boot.h"
#include "se_interface_bootloader.h"
#include "sfu_error.h"

#pragma comment(lib, "bcrypt.lib")

#define TEST_DOWNLOAD UINT32_C(0x32000000)
#define PAYLOAD_BYTES 4096U

/* mapping_export.h symbols resolved for host testing */
uint32_t __ICFEDIT_SLOT_Active_1_header__;
uint32_t __ICFEDIT_SLOT_Active_1_start__;
uint32_t __ICFEDIT_SLOT_Active_1_end__;
uint32_t __ICFEDIT_SLOT_Dwl_1_start__;
uint32_t __ICFEDIT_SLOT_Dwl_1_end__;

uint32_t uFlowCryptoValue = FLOW_CTRL_INIT_VALUE;
uint32_t uFlowProtectValue = FLOW_CTRL_INIT_VALUE;
uint32_t FlashSectorsAddress[] = {
    0x08000000U, 0x08008000U, 0x08010000U, 0x08018000U,
    0x08020000U, 0x08040000U, 0x08080000U, 0x080C0000U, 0x08100000U
};

static SbsfuTestFlash flash;
static uint8_t *active;
static uint8_t *download;
static bool header_sig_ok;
static uint8_t auth_bytes[PAYLOAD_BYTES];
static size_t auth_count;
static unsigned launch_calls;
static uint32_t launch_vector_addr;
static unsigned security_error_calls;
static unsigned dwl_erases;
static SFU_EXCPT_IdTypeDef last_exception;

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

void SFU_EXCPT_Security_Error(void)
{
    ++security_error_calls;
}

SFU_ErrorStatus SFU_LL_SECU_IWDG_Refresh(void)
{
    return SFU_SUCCESS;
}

uint32_t SFU_LL_FLASH_INT_GetSector(uint32_t Addr)
{
    uint32_t s = 0U;
    while (s < 8U && Addr >= FlashSectorsAddress[s + 1U]) { ++s; }
    return s;
}

uint32_t SFU_LL_FLASH_GetSector(uint32_t Addr)
{
    return Addr < 0x90000000U ? SFU_LL_FLASH_INT_GetSector(Addr) : INVALID_SECTOR;
}

SFU_ErrorStatus SFU_LL_FLASH_Read(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    memcpy(dst, src, len);
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_Write(SFU_FLASH_StatusTypeDef *status, uint8_t *dst,
                                   const uint8_t *src, uint32_t len)
{
    uint32_t i;
    for (i = 0U; i < len; ++i) { dst[i] &= src[i]; }
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_Erase_Size(SFU_FLASH_StatusTypeDef *status, uint8_t *start, uint32_t len)
{
    if ((uintptr_t)start == (uintptr_t)download) { ++dwl_erases; }
    memset(start, 0xFF, len);
    *status = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_Compare(const uint8_t *pFlash, const uint32_t Pattern1,
                                     const uint32_t Pattern2, uint32_t Length)
{
    uint32_t i;
    for (i = 0U; i < Length; i += 4U) {
        uint32_t v;
        memcpy(&v, pFlash + i, 4U);
        if (v != Pattern1 && v != Pattern2) { return SFU_ERROR; }
    }
    return SFU_SUCCESS;
}

void SFU_MPU_SysCall(uint32_t syscall, ...)
{
    va_list ap;
    assert(syscall == (uint32_t)SB_SYSCALL_LAUNCH_APP);
    va_start(ap, syscall);
    launch_vector_addr = va_arg(ap, uint32_t);
    va_end(ap);
    ++launch_calls;
}

SE_ErrorStatus SE_VerifyHeaderSignature(SE_StatusTypeDef *status, SE_FwRawHeaderTypeDef *header)
{
    (void)header;
    *status = header_sig_ok ? SE_OK : SE_SIGNATURE_ERR;
    return header_sig_ok ? SE_SUCCESS : SE_ERROR;
}

SE_ErrorStatus SE_AuthenticateFW_Init(SE_StatusTypeDef *status, SE_FwRawHeaderTypeDef *header, uint32_t type)
{
    (void)header;
    (void)type;
    auth_count = 0U;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_AuthenticateFW_Append(SE_StatusTypeDef *status, const uint8_t *input, int32_t bytes,
                                        uint8_t *output, int32_t *output_bytes)
{
    (void)output;
    memcpy(auth_bytes + auth_count, input, (size_t)bytes);
    auth_count += (size_t)bytes;
    *output_bytes = bytes;
    *status = SE_OK;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_AuthenticateFW_Finish(SE_StatusTypeDef *status, uint8_t *output, int32_t *bytes)
{
    hash(auth_bytes, auth_count, output);
    *bytes = 32;
    *status = SE_OK;
    return SE_SUCCESS;
}

static void setup_active(uint16_t version, uint32_t sp, uint32_t pc)
{
    SE_FwRawHeaderTypeDef hdr = sbsfu_test_header(version, PAYLOAD_BYTES);
    uint32_t vec[2] = {sp, pc};
    size_t i;
    SbsfuVersionIo io;
    sbsfu_test_flash_init(&flash, download);
    memset(active, 0xFF, SBSFU_ACTIVE_BYTES);
    for (i = 0U; i < PAYLOAD_BYTES; ++i) { active[SBSFU_IMAGE_OFFSET + i] = (uint8_t)(i + 3U); }
    memcpy(active + SBSFU_IMAGE_OFFSET, vec, sizeof vec);
    hash(active + SBSFU_IMAGE_OFFSET, PAYLOAD_BYTES, hdr.FwTag);
    memcpy(hdr.PartialFwTag, hdr.FwTag, SE_TAG_LEN);
    memcpy(active, &hdr, sizeof hdr);
    header_sig_ok = true;
    launch_calls = 0U;
    launch_vector_addr = 0U;
    security_error_calls = 0U;
    dwl_erases = 0U;
    last_exception = SFU_EXCPT_NONE;
    uFlowCryptoValue = FLOW_CTRL_INIT_VALUE;
    io = sbsfu_test_io(&flash);
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
}

int main(void)
{
    _set_error_mode(_OUT_TO_STDERR);
    active = VirtualAlloc((void *)(uintptr_t)SBSFU_ACTIVE_BASE, SBSFU_ACTIVE_BYTES,
                           MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    download = VirtualAlloc((void *)(uintptr_t)TEST_DOWNLOAD, SBSFU_DOWNLOAD_BYTES,
                             MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(active == (void *)(uintptr_t)SBSFU_ACTIVE_BASE && download == (void *)(uintptr_t)TEST_DOWNLOAD);

    /* 1. Active image v7 matches floor v7: metadata + payload + vectors + double-check + launch succeed */
    setup_active(7U, 0x20010000U, 0x08040409U);
    assert(SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1) == SFU_SUCCESS);
    assert(SFU_IMG_VerifyActiveImg(SLOT_ACTIVE_1) == SFU_SUCCESS);
    assert(uFlowCryptoValue == FLOW_CTRL_INTEGRITY);
    /* Second-pass ExecuteUserFw flow control */
    uFlowCryptoValue = FLOW_CTRL_INIT_VALUE;
    assert(SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1) == SFU_SUCCESS);
    assert(SFU_IMG_ControlActiveImgTag(SLOT_ACTIVE_1) == SFU_SUCCESS);
    assert(uFlowCryptoValue == FLOW_CTRL_INTEGRITY);
    uFlowCryptoValue ^= FLOW_STEP_LOCK_SERVICE;
    /* Note: in real MCU SB_SYSCALL_LAUNCH_APP does not return; host stub records call and returns SFU_ERROR */
    (void)SFU_IMG_LaunchActiveImg(SLOT_ACTIVE_1);
    assert(launch_calls == 1U && launch_vector_addr == SBSFU_VECTOR_BASE && security_error_calls == 0U);

    /* 1b. Missing FLOW_STEP_LOCK_SERVICE triggers security error before launch */
    launch_calls = 0U;
    uFlowCryptoValue = FLOW_CTRL_INTEGRITY;
    (void)SFU_IMG_LaunchActiveImg(SLOT_ACTIVE_1);
    assert(security_error_calls == 1U);

    /* 2. Active image v6 BELOW durable floor v7 MUST be rejected even with valid signature! */
    setup_active(6U, 0x20010000U, 0x08040409U);
    assert(SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1) == SFU_ERROR);
    assert(last_exception == SFU_EXCPT_VERSION_ERR);

    /* 3. Active image with invalid vector table (non-Thumb PC) MUST fail VerifyActiveImg & LaunchActiveImg */
    setup_active(7U, 0x20010000U, 0x08040408U);
    assert(SFU_IMG_VerifyActiveImgMetadata(SLOT_ACTIVE_1) == SFU_SUCCESS);
    assert(SFU_IMG_VerifyActiveImg(SLOT_ACTIVE_1) == SFU_ERROR);
    uFlowCryptoValue = FLOW_CTRL_LOCK_SERVICE;
    assert(SFU_IMG_LaunchActiveImg(SLOT_ACTIVE_1) == SFU_ERROR);
    assert(launch_calls == 0U);

    /* 4. CheckFwVersion has NO SFU_FW_VERSION_INIT_NUM bypass when CurrentVersion == 0 */
    setup_active(7U, 0x20010000U, 0x08040409U);
    assert(SFU_IMG_CheckFwVersion(SLOT_ACTIVE_1, 0U, 1U) == SFU_ERROR);
    assert(SFU_IMG_CheckFwVersion(SLOT_ACTIVE_1, 0U, 6U) == SFU_ERROR);
    assert(SFU_IMG_CheckFwVersion(SLOT_ACTIVE_1, 0U, 7U) == SFU_SUCCESS);
    assert(SFU_IMG_CheckFwVersion(SLOT_ACTIVE_1, 0U, 8U) == SFU_SUCCESS);

    /* 5. CheckCandidateVersion MUST NOT erase a retained pending-install candidate */
    setup_active(7U, 0x20010000U, 0x08040409U);
    fw_image_header_to_test = sbsfu_test_header(8U, PAYLOAD_BYTES);
    assert(sbsfu_update_accept(&fw_image_header_to_test) == SFU_SUCCESS);
    fw_image_header_to_test = sbsfu_test_header(7U, PAYLOAD_BYTES); /* lower than floor 8 */
    assert(SFU_IMG_CheckCandidateVersion(SLOT_DWL_1) == SFU_ERROR);
    assert(dwl_erases == 0U); /* protected because sbsfu_update_retained() is true */

    assert(VirtualFree(active, 0U, MEM_RELEASE));
    assert(VirtualFree(download, 0U, MEM_RELEASE));
    puts("PASS: native active verification, version floor enforcement, vector check and launch flow control");
    return 0;
}
