#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "sbsfu_fixture.h"

static SbsfuTestFlash flash;
static uint8_t download[SBSFU_DOWNLOAD_BYTES];

static void reset(void)
{
    SbsfuVersionIo io;
    sbsfu_test_flash_init(&flash, download);
    io = sbsfu_test_io(&flash);
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
}

static void check_header_and_vectors(void)
{
    SE_FwRawHeaderTypeDef header = sbsfu_test_header(8U, 4096U);
    reset();
    assert(sbsfu_update_header(&header) == SFU_SUCCESS);
    assert(sbsfu_update_check_version(9U, 8U) == SFU_ERROR);
    assert(sbsfu_update_check_version(0U, 6U) == SFU_ERROR);
    assert(sbsfu_update_check_version(0U, 8U) == SFU_SUCCESS);
    assert(sbsfu_update_vectors(&header, 0x20010000U, 0x08040409U) == SFU_SUCCESS);
    assert(sbsfu_update_vectors(&header, 0x20000000U, 0x08040409U) == SFU_ERROR);
    assert(sbsfu_update_vectors(&header, 0x2004C008U, 0x08040409U) == SFU_ERROR);
    assert(sbsfu_update_vectors(&header, 0x20010004U, 0x08040409U) == SFU_ERROR);
    assert(sbsfu_update_vectors(&header, 0x20010000U, 0x08040408U) == SFU_ERROR);
    assert(sbsfu_update_vectors(&header, 0x20010000U, 0x08000001U) == SFU_ERROR);
    assert(sbsfu_update_vectors(&header, 0x20010000U, 0x08041401U) == SFU_ERROR);
    header.ProtocolVersion = 2U;
    assert(sbsfu_update_header(&header) == SFU_ERROR);
    header.ProtocolVersion = 1U;
    header.FwSize = UINT32_MAX;
    assert(sbsfu_update_header(&header) == SFU_ERROR);
    header = sbsfu_test_header(8U, SBSFU_ACTIVE_BYTES - SBSFU_IMAGE_OFFSET);
    assert(sbsfu_update_header(&header) == SFU_SUCCESS);
    ++header.FwSize;
    ++header.PartialFwSize;
    assert(sbsfu_update_header(&header) == SFU_ERROR);
    header = sbsfu_test_header(8U, 4096U);
    header.PartialFwOffset = 16U;
    assert(sbsfu_update_header(&header) == SFU_ERROR);
    header = sbsfu_test_header(8U, 4096U);
    header.SFUMagic[3] = '2';
    assert(sbsfu_update_header(&header) == SFU_ERROR);
    assert(flash.erases == 0U && flash.writes == 0U);
}

static void check_incomplete_receive(void)
{
    SE_FwRawHeaderTypeDef header = sbsfu_test_header(8U, 4096U);
    SbsfuVersionIo io;
    reset();
    memcpy(download, &header, sizeof header);
    assert(sbsfu_update_begin_receive(&header, 5120U) == SFU_SUCCESS);
    assert(sbsfu_update_receive_bytes(5119U) == SFU_SUCCESS);
    assert(sbsfu_update_end_receive() == SFU_ERROR);
    io = sbsfu_test_io(&flash);
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(sbsfu_update_receipt_matches(&header) == SFU_ERROR);
    assert(sbsfu_versions.minimum_version == 7U);

    assert(sbsfu_update_begin_receive(&header, 5121U) == SFU_ERROR);
    assert(sbsfu_update_begin_receive(&header, 5120U) == SFU_SUCCESS);
    assert(sbsfu_update_receive_bytes(5121U) == SFU_ERROR);
    assert(sbsfu_update_end_receive() == SFU_ERROR);
    assert(sbsfu_update_receipt_matches(&header) == SFU_ERROR);
}

static void check_completed_receive_and_floor(void)
{
    SE_FwRawHeaderTypeDef header = sbsfu_test_header(8U, 4096U);
    SbsfuVersionIo io;
    reset();
    memcpy(download, &header, sizeof header);
    assert(sbsfu_update_begin_receive(&header, 5120U) == SFU_SUCCESS);
    assert(sbsfu_update_receive_bytes(1024U) == SFU_SUCCESS);
    assert(sbsfu_update_receive_bytes(4096U) == SFU_SUCCESS);
    assert(sbsfu_update_end_receive() == SFU_SUCCESS);
    io = sbsfu_test_io(&flash);
    assert(sbsfu_update_init(&io) == SFU_SUCCESS);
    assert(sbsfu_update_receipt_matches(&header) == SFU_SUCCESS);
    assert(sbsfu_versions.minimum_version == 7U);
    assert(sbsfu_update_accept(&header) == SFU_SUCCESS);
    assert(sbsfu_versions.pending && sbsfu_versions.minimum_version == 8U);
    assert(sbsfu_update_begin_receive(&header, 5120U) == SFU_ERROR);
    assert(sbsfu_update_complete() == SFU_SUCCESS);
    assert(!sbsfu_versions.pending);
    header.HeaderSignature[0] ^= 1U;
    assert(sbsfu_update_receipt_matches(&header) == SFU_ERROR);
}

static void check_io_failure(void)
{
    SE_FwRawHeaderTypeDef header = sbsfu_test_header(8U, 4096U);
    unsigned writes;
    reset();
    flash.fail_write = true;
    assert(sbsfu_update_accept(&header) == SFU_ERROR);
    writes = flash.writes;
    assert(sbsfu_update_begin_receive(&header, 5120U) == SFU_ERROR);
    assert(flash.writes == writes);
    assert(sbsfu_update_faulted());
}

int main(void)
{
    check_header_and_vectors();
    check_incomplete_receive();
    check_completed_receive_and_floor();
    check_io_failure();
    puts("PASS: native header bounds, version/vector policy and durable complete-reception boundary");
    return 0;
}
