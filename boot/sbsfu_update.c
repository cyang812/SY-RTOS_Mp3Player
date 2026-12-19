#include "sbsfu_update.h"
#include <string.h>

_Static_assert(sizeof(SE_FwRawHeaderTypeDef) == 320U, "Pinned signature-only ST header changed");

SbsfuVersionStore sbsfu_versions;
static SbsfuVersionIo metadata_io;
static SbsfuUpdateError last_error;
static bool storage_fault;
static bool retained;
static bool receiving;
static uint32_t expected_bytes;
static uint32_t received_bytes;
static uint8_t expected_signature[64];

static SFU_ErrorStatus reject(SbsfuUpdateError error)
{
    last_error = error;
    return SFU_ERROR;
}

static SFU_ErrorStatus io_error(void)
{
    storage_fault = true;
    return reject(SBSFU_UPDATE_STORAGE);
}

SFU_ErrorStatus sbsfu_update_init(const SbsfuVersionIo *io)
{
    SbsfuVersionResult result;
    storage_fault = false;
    retained = false;
    receiving = false;
    last_error = SBSFU_UPDATE_NONE;
    if (io == NULL) { return reject(SBSFU_UPDATE_FLOOR); }
    metadata_io = *io;
    result = sbsfu_version_open(&sbsfu_versions, io);
    if (result != SBSFU_VERSION_OK) {
        storage_fault = true;
        return reject(SBSFU_UPDATE_FLOOR);
    }
    retained = sbsfu_versions.pending;
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_header(const SE_FwRawHeaderTypeDef *header)
{
    size_t i;
    if (header == NULL || memcmp(header->SFUMagic, "SFU1", 4U) != 0 ||
        header->ProtocolVersion != 1U || header->FwVersion == 0U ||
        header->FwSize < 10U || header->FwSize > SBSFU_PAYLOAD_MAX ||
        header->PartialFwOffset != 0U || header->PartialFwSize != header->FwSize ||
        memcmp(header->PartialFwTag, header->FwTag, SE_TAG_LEN) != 0) {
        return reject(SBSFU_UPDATE_HEADER);
    }
    for (i = 0U; i < sizeof header->Reserved; ++i) {
        if (header->Reserved[i] != 0U) { return reject(SBSFU_UPDATE_HEADER); }
    }
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_check_version(uint16_t current, uint16_t candidate)
{
    if (storage_fault || !sbsfu_versions.ready) { return reject(SBSFU_UPDATE_FLOOR); }
    if (candidate < current || sbsfu_version_check(&sbsfu_versions, candidate) != SBSFU_VERSION_OK) {
        return reject(SBSFU_UPDATE_VERSION);
    }
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_vectors(const SE_FwRawHeaderTypeDef *header, uint32_t sp, uint32_t pc)
{
    uint32_t entry = pc & ~UINT32_C(1);
    if (sbsfu_update_header(header) != SFU_SUCCESS ||
        sbsfu_update_check_version(0U, header->FwVersion) != SFU_SUCCESS) {
        return SFU_ERROR;
    }
    if ((sp & 7U) != 0U || sp <= SBSFU_SRAM_BASE || sp > SBSFU_SRAM_STACK_LIMIT ||
        (pc & 1U) == 0U || entry < SBSFU_VECTOR_BASE + 8U ||
        entry - SBSFU_VECTOR_BASE >= header->FwSize) {
        return reject(SBSFU_UPDATE_VECTOR);
    }
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_accept(const SE_FwRawHeaderTypeDef *authenticated_header)
{
    if (sbsfu_update_header(authenticated_header) != SFU_SUCCESS ||
        sbsfu_update_check_version(0U, authenticated_header->FwVersion) != SFU_SUCCESS) {
        return SFU_ERROR;
    }
    if (sbsfu_version_accept(&sbsfu_versions, authenticated_header->FwVersion) != SBSFU_VERSION_OK) {
        storage_fault = true;
        return reject(SBSFU_UPDATE_FLOOR);
    }
    retained = true;
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_complete(void)
{
    if (storage_fault || sbsfu_version_complete(&sbsfu_versions) != SBSFU_VERSION_OK) {
        storage_fault = true;
        return reject(SBSFU_UPDATE_FLOOR);
    }
    retained = false;
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_receipt_matches(const SE_FwRawHeaderTypeDef *header)
{
    SbsfuReceiptResult result;
    if (storage_fault || sbsfu_update_header(header) != SFU_SUCCESS) { return SFU_ERROR; }
    result = sbsfu_receipt_match(&metadata_io, header->HeaderSignature, header->FwSize + SBSFU_IMAGE_OFFSET);
    if (result == SBSFU_RECEIPT_IO_ERROR) { return io_error(); }
    return result == SBSFU_RECEIPT_OK ? SFU_SUCCESS : reject(SBSFU_UPDATE_RECEIVE);
}

SFU_ErrorStatus sbsfu_update_begin_receive(const SE_FwRawHeaderTypeDef *header, uint32_t bytes)
{
    receiving = false;
    if (storage_fault || !sbsfu_versions.ready) { return reject(SBSFU_UPDATE_FLOOR); }
    if (retained) { return reject(SBSFU_UPDATE_RETAINED); }
    if (sbsfu_update_header(header) != SFU_SUCCESS ||
        sbsfu_update_check_version(0U, header->FwVersion) != SFU_SUCCESS ||
        bytes != header->FwSize + SBSFU_IMAGE_OFFSET) {
        return reject(SBSFU_UPDATE_RECEIVE);
    }
    if (sbsfu_receipt_clear(&metadata_io) != SBSFU_RECEIPT_OK) { return io_error(); }
    memcpy(expected_signature, header->HeaderSignature, sizeof expected_signature);
    expected_bytes = bytes;
    received_bytes = 0U;
    receiving = true;
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_receive_bytes(uint32_t bytes)
{
    if (!receiving || bytes == 0U || bytes > expected_bytes - received_bytes) {
        receiving = false;
        return reject(SBSFU_UPDATE_RECEIVE);
    }
    received_bytes += bytes;
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_end_receive(void)
{
    SE_FwRawHeaderTypeDef header;
    if (!receiving || received_bytes != expected_bytes) {
        receiving = false;
        return reject(SBSFU_UPDATE_RECEIVE);
    }
    receiving = false;
    if (!metadata_io.read(metadata_io.context, SBSFU_DOWNLOAD_QSPI_OFFSET, (uint8_t *)&header, sizeof header)) {
        return io_error();
    }
    if (sbsfu_update_header(&header) != SFU_SUCCESS ||
        header.FwSize + SBSFU_IMAGE_OFFSET != expected_bytes ||
        memcmp(header.HeaderSignature, expected_signature, sizeof expected_signature) != 0) {
        return reject(SBSFU_UPDATE_RECEIVE);
    }
    if (sbsfu_receipt_complete(&metadata_io, expected_signature, expected_bytes) != SBSFU_RECEIPT_OK) {
        return io_error();
    }
    return SFU_SUCCESS;
}

SFU_ErrorStatus sbsfu_update_clear_receipt(void)
{
    if (storage_fault || retained) { return reject(SBSFU_UPDATE_RETAINED); }
    return sbsfu_receipt_clear(&metadata_io) == SBSFU_RECEIPT_OK ? SFU_SUCCESS : io_error();
}

void sbsfu_update_abort_receive(void)
{
    receiving = false;
}

void sbsfu_update_candidate_bad(void)
{
    if (!storage_fault) { retained = false; }
}

void sbsfu_update_io_failed(void)
{
    storage_fault = true;
    last_error = SBSFU_UPDATE_STORAGE;
}

bool sbsfu_update_faulted(void)
{
    return storage_fault;
}

bool sbsfu_update_retained(void)
{
    return retained;
}

SbsfuUpdateError sbsfu_update_error(void)
{
    return last_error;
}
