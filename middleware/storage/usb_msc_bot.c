#include "usb_msc_bot.h"
#include <string.h>

#define USB_REQ_GET_STATUS        0x00U
#define USB_REQ_CLEAR_FEATURE     0x01U
#define USB_REQ_SET_FEATURE       0x03U
#define USB_REQ_SET_ADDRESS       0x05U
#define USB_REQ_GET_DESCRIPTOR    0x06U
#define USB_REQ_GET_CONFIGURATION 0x08U
#define USB_REQ_SET_CONFIGURATION 0x09U
#define USB_REQ_GET_INTERFACE     0x0AU
#define USB_REQ_SET_INTERFACE     0x0BU

#define USB_DESC_DEVICE           0x01U
#define USB_DESC_CONFIGURATION    0x02U
#define USB_DESC_STRING           0x03U

#define USB_FEATURE_EP_HALT       0x0000U

#define USB_MSC_REQ_GET_MAX_LUN   0xFEU
#define USB_MSC_REQ_BOT_RESET     0xFFU

#define USB_EP_BULK_OUT           0x01U
#define USB_EP_BULK_IN            0x81U

#define USB_BOT_CBW_SIGNATURE     0x43425355UL
#define USB_BOT_CSW_SIGNATURE     0x53425355UL

#define SCSI_TEST_UNIT_READY              0x00U
#define SCSI_REQUEST_SENSE                0x03U
#define SCSI_INQUIRY                      0x12U
#define SCSI_MODE_SENSE_6                 0x1AU
#define SCSI_START_STOP_UNIT              0x1BU
#define SCSI_PREVENT_ALLOW_MEDIUM_REMOVAL 0x1EU
#define SCSI_READ_FORMAT_CAPACITIES       0x23U
#define SCSI_READ_CAPACITY_10             0x25U
#define SCSI_READ_10                      0x28U
#define SCSI_WRITE_10                     0x2AU
#define SCSI_VERIFY_10                    0x2FU
#define SCSI_SYNCHRONIZE_CACHE_10         0x35U
#define SCSI_MODE_SENSE_10                0x5AU

#define SCSI_SK_NO_SENSE        0x00U
#define SCSI_SK_NOT_READY       0x02U
#define SCSI_SK_MEDIUM_ERROR    0x03U
#define SCSI_SK_ILLEGAL_REQUEST 0x05U

#define SCSI_ASC_NONE              0x00U
#define SCSI_ASC_WRITE_FAULT       0x03U
#define SCSI_ASC_READ_ERROR        0x11U
#define SCSI_ASC_INVALID_OPCODE    0x20U
#define SCSI_ASC_LBA_OUT_OF_RANGE  0x21U
#define SCSI_ASC_INVALID_CDB_FIELD 0x24U
#define SCSI_ASC_MEDIUM_NOT_PRES   0x3AU

static const uint8_t k_device_desc[18] = {
    18U,               /* bLength */
    USB_DESC_DEVICE,   /* bDescriptorType */
    0x00U, 0x02U,      /* bcdUSB = 2.00 */
    0x00U,             /* bDeviceClass (per-interface) */
    0x00U,             /* bDeviceSubClass */
    0x00U,             /* bDeviceProtocol */
    USB_MSC_EP0_MPS,   /* bMaxPacketSize0 = 64 */
    0x83U, 0x04U,      /* idVendor = 0x0483 (STMicroelectronics) */
    0x20U, 0x57U,      /* idProduct = 0x5720 (MSC) */
    0x00U, 0x02U,      /* bcdDevice = 2.00 */
    1U,                /* iManufacturer */
    2U,                /* iProduct */
    3U,                /* iSerialNumber */
    1U                 /* bNumConfigurations */
};

static const uint8_t k_config_desc[32] = {
    /* Configuration Descriptor (9 B) */
    9U, USB_DESC_CONFIGURATION,
    32U, 0x00U,        /* wTotalLength = 32 */
    1U,                /* bNumInterfaces = 1 */
    1U,                /* bConfigurationValue = 1 */
    0U,                /* iConfiguration */
    0xC0U,             /* bmAttributes = Self-powered */
    50U,               /* bMaxPower = 100 mA */

    /* Interface Descriptor (9 B): Mass Storage / Transparent SCSI / BOT */
    9U, 0x04U,
    0U,                /* bInterfaceNumber = 0 */
    0U,                /* bAlternateSetting = 0 */
    2U,                /* bNumEndpoints = 2 */
    0x08U,             /* bInterfaceClass = Mass Storage */
    0x06U,             /* bInterfaceSubClass = SCSI Transparent */
    0x50U,             /* bInterfaceProtocol = Bulk-Only Transport */
    0U,                /* iInterface */

    /* Endpoint 1 IN Descriptor (7 B) */
    7U, 0x05U,
    USB_EP_BULK_IN,    /* bEndpointAddress = 0x81 */
    0x02U,             /* bmAttributes = Bulk */
    USB_MSC_BULK_MPS, 0x00U,
    0U,

    /* Endpoint 1 OUT Descriptor (7 B) */
    7U, 0x05U,
    USB_EP_BULK_OUT,   /* bEndpointAddress = 0x01 */
    0x02U,             /* bmAttributes = Bulk */
    USB_MSC_BULK_MPS, 0x00U,
    0U
};

static const char k_str_mfg[]    = "SY-RTOS";
static const char k_str_prod[]   = "SY-RTOS MP3 SD Reader";
/* BOT 1.0 §4.1.1: >= 12 uppercase hex digits ('0'..'9', 'A'..'F') */
static const char k_str_serial[] = "5359373436303031";

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint16_t read_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFU);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

static void clear_action(UsbBotAction *action)
{
    if (action != NULL) {
        memset(action, 0, sizeof(*action));
    }
}

static void set_sense(UsbBotDevice *dev, uint8_t key, uint8_t asc, uint8_t ascq)
{
    dev->sense_key = key;
    dev->sense_asc = asc;
    dev->sense_ascq = ascq;
}

static bool media_ready(const UsbBotDevice *dev)
{
    return dev->media_present && !dev->ejected && dev->block_count > 0U;
}

static void reset_bot_transfer(UsbBotDevice *dev)
{
    dev->reset_epoch++;
    dev->wedged = false;
    dev->ep_in_stalled = false;
    dev->ep_out_stalled = false;
    dev->bulk_out_armed = false;
    dev->bot_state = USB_BOT_IDLE;
    dev->xfer_lba = 0U;
    dev->xfer_blocks_rem = 0U;
    dev->chunk_sectors = 0U;
    dev->buf_offset = 0U;
    dev->buf_len = 0U;
    dev->disk_op = USB_BOT_DISK_NONE;
    dev->disk_lba = 0U;
    dev->disk_sectors = 0U;
}

static uint16_t build_ascii_string_desc(uint8_t *dst, size_t cap, const char *ascii)
{
    size_t n = strlen(ascii);
    size_t total = 2U + n * 2U;
    size_t i;

    if (total > cap || total > 254U) {
        return 0U;
    }
    dst[0] = (uint8_t)total;
    dst[1] = USB_DESC_STRING;
    for (i = 0U; i < n; ++i) {
        dst[2U + i * 2U] = (uint8_t)ascii[i];
        dst[3U + i * 2U] = 0x00U;
    }
    return (uint16_t)total;
}

static void start_ep0_in(UsbBotDevice *dev, uint16_t desc_len, uint16_t w_length,
                         UsbBotAction *action)
{
    uint16_t to_send = desc_len < w_length ? desc_len : w_length;
    uint16_t chunk = to_send > USB_MSC_EP0_MPS ? USB_MSC_EP0_MPS : to_send;

    dev->ep0_total = to_send;
    dev->ep0_offset = chunk;
    dev->ep0_need_zlp = (desc_len < w_length) && (to_send > 0U) &&
                        ((to_send % USB_MSC_EP0_MPS) == 0U);
    dev->ep0_state = USB_EP0_DATA_IN;
    action->ep0_tx = true;
    action->ep0_tx_buf = to_send > 0U ? dev->ep0_buf : NULL;
    action->ep0_tx_len = chunk;
}

static void start_ep0_status_in(UsbBotDevice *dev, UsbBotAction *action)
{
    dev->ep0_state = USB_EP0_STATUS_IN;
    action->ep0_arm_setup = true;
    action->ep0_tx = true;
    action->ep0_tx_buf = NULL;
    action->ep0_tx_len = 0U;
}

static void stall_ep0(UsbBotDevice *dev, UsbBotAction *action)
{
    dev->ep0_state = USB_EP0_IDLE;
    action->ep0_stall = true;
}

static void enter_wedge(UsbBotDevice *dev, UsbBotAction *action)
{
    dev->wedged = true;
    dev->ep_in_stalled = true;
    dev->ep_out_stalled = true;
    dev->bulk_out_armed = false;
    dev->bot_state = USB_BOT_WEDGED;
    dev->disk_op = USB_BOT_DISK_NONE;
    action->stall_bulk_in = true;
    action->stall_bulk_out = true;
}

static void build_csw(UsbBotDevice *dev, uint8_t status, uint32_t residue)
{
    dev->csw_status = status;
    write_le32(&dev->csw_buf[0], USB_BOT_CSW_SIGNATURE);
    write_le32(&dev->csw_buf[4], dev->cbw_tag);
    write_le32(&dev->csw_buf[8], residue);
    dev->csw_buf[12] = status;
}

static void queue_csw_now(UsbBotDevice *dev, UsbBotAction *action)
{
    dev->bot_state = USB_BOT_CSW_IN;
    action->bulk_in_tx = true;
    action->bulk_in_buf = dev->csw_buf;
    action->bulk_in_len = USB_BOT_CSW_LEN;
}

static void finish_zero_data(UsbBotDevice *dev, uint8_t status, UsbBotAction *action)
{
    build_csw(dev, status, dev->cbw_data_len);
    if (dev->cbw_data_len == 0U) {
        queue_csw_now(dev, action);
    } else if ((dev->cbw_flags & 0x80U) != 0U) {
        dev->ep_in_stalled = true;
        dev->bot_state = USB_BOT_WAIT_IN_CLEAR_STALL;
        action->stall_bulk_in = true;
    } else {
        dev->ep_out_stalled = true;
        action->stall_bulk_out = true;
        queue_csw_now(dev, action);
    }
}

static void finish_phase_error(UsbBotDevice *dev, UsbBotAction *action)
{
    build_csw(dev, USB_BOT_CSW_PHASE_ERROR, 0U);
    if (dev->cbw_data_len == 0U) {
        queue_csw_now(dev, action);
    } else if ((dev->cbw_flags & 0x80U) != 0U) {
        dev->ep_in_stalled = true;
        dev->bot_state = USB_BOT_WAIT_IN_CLEAR_STALL;
        action->stall_bulk_in = true;
    } else {
        dev->ep_out_stalled = true;
        action->stall_bulk_out = true;
        queue_csw_now(dev, action);
    }
}

static void send_meta_data_in(UsbBotDevice *dev, uint16_t resp_len,
                              bool exact_len, UsbBotAction *action)
{
    uint16_t first_pkt;

    if (resp_len > 0U) {
        if (dev->cbw_data_len == 0U || (dev->cbw_flags & 0x80U) == 0U) {
            finish_phase_error(dev, action);
            return;
        }
        if (dev->cbw_data_len < resp_len) {
            if (exact_len) {
                finish_phase_error(dev, action);
                return;
            }
            resp_len = (uint16_t)dev->cbw_data_len;
        }
    }

    if (resp_len == 0U) {
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        return;
    }

    first_pkt = resp_len > USB_MSC_BULK_MPS ? USB_MSC_BULK_MPS : resp_len;
    dev->xfer_blocks_rem = 0U;
    dev->buf_len = resp_len;
    dev->buf_offset = first_pkt;
    dev->cbw_bytes_done = first_pkt;
    dev->bot_state = USB_BOT_DATA_IN;
    action->bulk_in_tx = true;
    action->bulk_in_buf = dev->data_buf;
    action->bulk_in_len = first_pkt;
}

static bool lba_range_valid(const UsbBotDevice *dev, uint32_t lba, uint16_t blocks)
{
    if (lba >= dev->block_count) {
        return false;
    }
    return (uint32_t)blocks <= (dev->block_count - lba);
}

static void handle_scsi_read10(UsbBotDevice *dev, const uint8_t *cdb,
                               uint8_t cdb_len, UsbBotAction *action)
{
    uint32_t lba;
    uint16_t blocks;
    uint32_t expected_bytes;

    if (cdb_len < 10U) {
        set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }

    lba = read_be32(&cdb[2]);
    blocks = read_be16(&cdb[7]);
    expected_bytes = (uint32_t)blocks * USB_MSC_SECTOR_BYTES;

    if (blocks == 0U) {
        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            return;
        }
        if (lba >= dev->block_count) {
            set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LBA_OUT_OF_RANGE, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            return;
        }
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        return;
    }

    /* BOT 1.0 §6.7: check Hn < Di, Ho <> Di, Hi < Di BEFORE command execution */
    if (dev->cbw_data_len == 0U || (dev->cbw_flags & 0x80U) == 0U ||
        dev->cbw_data_len < expected_bytes) {
        finish_phase_error(dev, action);
        return;
    }

    if (!media_ready(dev)) {
        set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }
    if (!lba_range_valid(dev, lba, blocks)) {
        set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LBA_OUT_OF_RANGE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }

    set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
    dev->xfer_lba = lba;
    dev->xfer_blocks_rem = blocks;
    dev->chunk_sectors = blocks > USB_MSC_BUF_SECTORS ? USB_MSC_BUF_SECTORS : blocks;
    dev->buf_offset = 0U;
    dev->buf_len = 0U;
    dev->bot_state = USB_BOT_READ_WAIT_DISK;
    dev->disk_op = USB_BOT_DISK_READ;
    dev->disk_lba = lba;
    dev->disk_sectors = dev->chunk_sectors;
}

static void handle_scsi_write10(UsbBotDevice *dev, const uint8_t *cdb,
                                uint8_t cdb_len, UsbBotAction *action)
{
    uint32_t lba;
    uint16_t blocks;
    uint32_t expected_bytes;

    if (cdb_len < 10U) {
        set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }

    lba = read_be32(&cdb[2]);
    blocks = read_be16(&cdb[7]);
    expected_bytes = (uint32_t)blocks * USB_MSC_SECTOR_BYTES;

    if (blocks == 0U) {
        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            return;
        }
        if (lba >= dev->block_count) {
            set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LBA_OUT_OF_RANGE, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            return;
        }
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        return;
    }

    /* BOT 1.0 §6.7: check Hn < Do, Hi <> Do, Ho < Do BEFORE command execution */
    if (dev->cbw_data_len == 0U || (dev->cbw_flags & 0x80U) != 0U ||
        dev->cbw_data_len < expected_bytes) {
        finish_phase_error(dev, action);
        return;
    }

    if (!media_ready(dev)) {
        set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }
    if (!lba_range_valid(dev, lba, blocks)) {
        set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LBA_OUT_OF_RANGE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        return;
    }

    set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
    dev->xfer_lba = lba;
    dev->xfer_blocks_rem = blocks;
    dev->chunk_sectors = blocks > USB_MSC_BUF_SECTORS ? USB_MSC_BUF_SECTORS : blocks;
    dev->buf_offset = 0U;
    dev->buf_len = (uint16_t)(dev->chunk_sectors * USB_MSC_SECTOR_BYTES);
    dev->bot_state = USB_BOT_DATA_OUT;
    dev->bulk_out_armed = true;
    action->bulk_out_rx = true;
}

static void handle_cbw(UsbBotDevice *dev, const uint8_t *cbw, uint32_t len,
                       UsbBotAction *action)
{
    uint8_t lun;
    uint8_t cdb_len;
    const uint8_t *cdb;

    if (len != USB_BOT_CBW_LEN || read_le32(&cbw[0]) != USB_BOT_CBW_SIGNATURE) {
        enter_wedge(dev, action);
        return;
    }

    lun = (uint8_t)(cbw[13] & 0x0FU);
    cdb_len = (uint8_t)(cbw[14] & 0x1FU);
    if (lun != 0U || cdb_len == 0U || cdb_len > 16U) {
        enter_wedge(dev, action);
        return;
    }

    dev->cbw_tag = read_le32(&cbw[4]);
    dev->cbw_data_len = read_le32(&cbw[8]);
    dev->cbw_bytes_done = 0U;
    dev->cbw_flags = cbw[12];
    cdb = &cbw[15];

    switch (cdb[0]) {
    case SCSI_TEST_UNIT_READY:
        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        } else {
            set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
            finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        }
        break;

    case SCSI_REQUEST_SENSE: {
        uint16_t alloc_len = cdb_len >= 5U ? cdb[4] : 18U;
        uint16_t resp_len;

        memset(dev->data_buf, 0, 18U);
        dev->data_buf[0] = 0x70U;
        dev->data_buf[2] = (uint8_t)(dev->sense_key & 0x0FU);
        dev->data_buf[7] = 10U;
        dev->data_buf[12] = dev->sense_asc;
        dev->data_buf[13] = dev->sense_ascq;

        if (alloc_len == 0U && dev->cbw_data_len >= 18U) {
            alloc_len = 18U;
        }
        resp_len = alloc_len < 18U ? alloc_len : 18U;
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, resp_len, false, action);
        break;
    }

    case SCSI_INQUIRY: {
        uint16_t alloc_len;
        uint16_t full_len;
        uint16_t resp_len;

        if (cdb_len < 5U) {
            set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        alloc_len = read_be16(&cdb[3]);
        if ((cdb[1] & 0x01U) != 0U) {
            /* EVPD = 1 */
            if (cdb[2] == 0x00U) {
                memset(dev->data_buf, 0, 6U);
                dev->data_buf[0] = 0x00U;
                dev->data_buf[1] = 0x00U;
                dev->data_buf[2] = 0x00U;
                dev->data_buf[3] = 2U;
                dev->data_buf[4] = 0x00U;
                dev->data_buf[5] = 0x80U;
                full_len = 6U;
            } else if (cdb[2] == 0x80U) {
                size_t sn_len = strlen(k_str_serial);
                memset(dev->data_buf, 0, 4U + sn_len);
                dev->data_buf[0] = 0x00U;
                dev->data_buf[1] = 0x80U;
                dev->data_buf[2] = 0x00U;
                dev->data_buf[3] = (uint8_t)sn_len;
                memcpy(&dev->data_buf[4], k_str_serial, sn_len);
                full_len = (uint16_t)(4U + sn_len);
            } else {
                set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
                finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
                break;
            }
        } else {
            if (cdb[2] != 0x00U) {
                set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
                finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
                break;
            }
            memset(dev->data_buf, 0, 36U);
            dev->data_buf[0] = 0x00U; /* Direct-access block device */
            dev->data_buf[1] = 0x80U; /* RMB = 1 (Removable Media) */
            dev->data_buf[2] = 0x04U; /* SPC-2 */
            dev->data_buf[3] = 0x02U; /* Response data format */
            dev->data_buf[4] = 31U;   /* Additional length */
            memcpy(&dev->data_buf[8],  "SY-RTOS ", 8U);
            memcpy(&dev->data_buf[16], "MP3 SD Reader   ", 16U);
            memcpy(&dev->data_buf[32], "0200", 4U);
            full_len = 36U;
        }
        resp_len = alloc_len < full_len ? alloc_len : full_len;
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, resp_len, false, action);
        break;
    }

    case SCSI_MODE_SENSE_6: {
        uint16_t alloc_len;
        uint16_t resp_len;

        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        alloc_len = cdb_len >= 5U ? cdb[4] : 4U;
        dev->data_buf[0] = 0x03U; /* Mode data length = 3 */
        dev->data_buf[1] = 0x00U; /* Medium type */
        dev->data_buf[2] = 0x00U; /* WP = 0 (writable) */
        dev->data_buf[3] = 0x00U; /* Block descriptor length = 0 */
        resp_len = alloc_len < 4U ? alloc_len : 4U;
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, resp_len, false, action);
        break;
    }

    case SCSI_MODE_SENSE_10: {
        uint16_t alloc_len;
        uint16_t resp_len;

        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        alloc_len = cdb_len >= 9U ? read_be16(&cdb[7]) : 8U;
        memset(dev->data_buf, 0, 8U);
        dev->data_buf[1] = 0x06U; /* Mode data length = 6 */
        resp_len = alloc_len < 8U ? alloc_len : 8U;
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, resp_len, false, action);
        break;
    }

    case SCSI_START_STOP_UNIT: {
        if (cdb_len >= 5U && ((cdb[4] >> 4) & 0x0FU) == 0U) {
            bool loej = (cdb[4] & 0x02U) != 0U;
            bool start = (cdb[4] & 0x01U) != 0U;
            if (loej) {
                if (!start) {
                    dev->ejected = true;
                } else if (dev->media_present && dev->block_count > 0U) {
                    dev->ejected = false;
                }
            }
        }
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        break;
    }

    case SCSI_PREVENT_ALLOW_MEDIUM_REMOVAL:
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        break;

    case SCSI_READ_FORMAT_CAPACITIES: {
        uint16_t alloc_len;
        uint16_t resp_len;

        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        alloc_len = cdb_len >= 9U ? read_be16(&cdb[7]) : 12U;
        memset(dev->data_buf, 0, 12U);
        dev->data_buf[3] = 0x08U;
        write_be32(&dev->data_buf[4], dev->block_count);
        dev->data_buf[8] = 0x02U; /* Formatted media */
        dev->data_buf[9] = 0x00U;
        dev->data_buf[10] = 0x02U; /* 512 bytes/sector */
        dev->data_buf[11] = 0x00U;
        resp_len = alloc_len < 12U ? alloc_len : 12U;
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, resp_len, false, action);
        break;
    }

    case SCSI_READ_CAPACITY_10:
        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        write_be32(&dev->data_buf[0], dev->block_count - 1U);
        write_be32(&dev->data_buf[4], USB_MSC_SECTOR_BYTES);
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        send_meta_data_in(dev, 8U, true, action);
        break;

    case SCSI_READ_10:
        handle_scsi_read10(dev, cdb, cdb_len, action);
        break;

    case SCSI_WRITE_10:
        handle_scsi_write10(dev, cdb, cdb_len, action);
        break;

    case SCSI_VERIFY_10: {
        uint32_t lba;
        uint16_t blocks;

        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        if (cdb_len < 10U || (cdb[1] & 0x02U) != 0U) {
            set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_CDB_FIELD, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        lba = read_be32(&cdb[2]);
        blocks = read_be16(&cdb[7]);
        if ((blocks == 0U && lba >= dev->block_count) ||
            (blocks > 0U && !lba_range_valid(dev, lba, blocks))) {
            set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_LBA_OUT_OF_RANGE, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
            break;
        }
        set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        break;
    }

    case SCSI_SYNCHRONIZE_CACHE_10:
        if (!media_ready(dev)) {
            set_sense(dev, SCSI_SK_NOT_READY, SCSI_ASC_MEDIUM_NOT_PRES, 0U);
            finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        } else {
            set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
            finish_zero_data(dev, USB_BOT_CSW_PASSED, action);
        }
        break;

    default:
        set_sense(dev, SCSI_SK_ILLEGAL_REQUEST, SCSI_ASC_INVALID_OPCODE, 0U);
        finish_zero_data(dev, USB_BOT_CSW_FAILED, action);
        break;
    }
}

void usb_bot_init(UsbBotDevice *dev, uint32_t block_count, bool media_present)
{
    if (dev == NULL) {
        return;
    }
    memset(dev, 0, sizeof(*dev));
    dev->reset_epoch++;
    usb_bot_set_media(dev, block_count, media_present);
}

void usb_bot_set_media(UsbBotDevice *dev, uint32_t block_count, bool media_present)
{
    if (dev == NULL) {
        return;
    }
    dev->media_present = media_present && (block_count > 0U);
    dev->block_count = dev->media_present ? block_count : 0U;
    dev->ejected = false;
    set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
}

void usb_bot_on_bus_reset(UsbBotDevice *dev, UsbBotAction *action)
{
    clear_action(action);
    if (dev == NULL) {
        return;
    }
    dev->address = 0U;
    dev->configured = false;
    dev->ejected = false;
    dev->ep0_state = USB_EP0_IDLE;
    dev->ep0_need_zlp = false;
    dev->ep0_offset = 0U;
    dev->ep0_total = 0U;
    reset_bot_transfer(dev);
    set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
    if (action != NULL) {
        action->close_bulk_eps = true;
    }
}

void usb_bot_on_setup(UsbBotDevice *dev, const uint8_t setup[8], UsbBotAction *action)
{
    UsbBotAction local_act;
    UsbBotAction *act = action != NULL ? action : &local_act;
    uint8_t bm_req;
    uint8_t b_req;
    uint16_t w_value;
    uint16_t w_index;
    uint16_t w_length;
    uint8_t req_type;
    uint8_t recipient;

    clear_action(act);
    if (dev == NULL || setup == NULL) {
        return;
    }

    dev->ep0_state = USB_EP0_IDLE;
    dev->ep0_need_zlp = false;

    bm_req = setup[0];
    b_req = setup[1];
    w_value = (uint16_t)setup[2] | ((uint16_t)setup[3] << 8);
    w_index = (uint16_t)setup[4] | ((uint16_t)setup[5] << 8);
    w_length = (uint16_t)setup[6] | ((uint16_t)setup[7] << 8);
    req_type = (uint8_t)(bm_req & 0x60U);
    recipient = (uint8_t)(bm_req & 0x1FU);

    if (req_type == 0x00U) {
        /* Standard USB Chapter-9 Requests */
        if (recipient == 0x00U) {
            switch (b_req) {
            case USB_REQ_GET_DESCRIPTOR: {
                uint8_t desc_type = (uint8_t)(w_value >> 8);
                uint8_t desc_idx = (uint8_t)(w_value & 0xFFU);
                uint16_t desc_len = 0U;

                if ((bm_req & 0x80U) == 0U) {
                    stall_ep0(dev, act);
                    return;
                }
                if (desc_type == USB_DESC_DEVICE && desc_idx == 0U) {
                    memcpy(dev->ep0_buf, k_device_desc, sizeof(k_device_desc));
                    desc_len = (uint16_t)sizeof(k_device_desc);
                } else if (desc_type == USB_DESC_CONFIGURATION && desc_idx == 0U) {
                    memcpy(dev->ep0_buf, k_config_desc, sizeof(k_config_desc));
                    desc_len = (uint16_t)sizeof(k_config_desc);
                } else if (desc_type == USB_DESC_STRING) {
                    if (desc_idx == 0U) {
                        dev->ep0_buf[0] = 4U;
                        dev->ep0_buf[1] = USB_DESC_STRING;
                        dev->ep0_buf[2] = 0x09U;
                        dev->ep0_buf[3] = 0x04U;
                        desc_len = 4U;
                    } else if (desc_idx == 1U) {
                        desc_len = build_ascii_string_desc(dev->ep0_buf,
                                                           sizeof(dev->ep0_buf),
                                                           k_str_mfg);
                    } else if (desc_idx == 2U) {
                        desc_len = build_ascii_string_desc(dev->ep0_buf,
                                                           sizeof(dev->ep0_buf),
                                                           k_str_prod);
                    } else if (desc_idx == 3U) {
                        desc_len = build_ascii_string_desc(dev->ep0_buf,
                                                           sizeof(dev->ep0_buf),
                                                           k_str_serial);
                    } else {
                        stall_ep0(dev, act);
                        return;
                    }
                } else {
                    /* Includes DEVICE_QUALIFIER (0x06), OTHER_SPEED (0x07), BOS (0x0F) */
                    stall_ep0(dev, act);
                    return;
                }
                start_ep0_in(dev, desc_len, w_length, act);
                return;
            }

            case USB_REQ_SET_ADDRESS:
                if ((bm_req & 0x80U) != 0U || w_value > 127U ||
                    w_index != 0U || w_length != 0U || dev->configured) {
                    stall_ep0(dev, act);
                    return;
                }
                dev->address = (uint8_t)w_value;
                act->set_address = true;
                act->address = (uint8_t)w_value;
                start_ep0_status_in(dev, act);
                return;

            case USB_REQ_SET_CONFIGURATION:
                if ((bm_req & 0x80U) != 0U || w_index != 0U || w_length != 0U) {
                    stall_ep0(dev, act);
                    return;
                }
                if (w_value == 1U) {
                    dev->configured = true;
                    reset_bot_transfer(dev);
                    dev->bulk_out_armed = true;
                    act->open_bulk_eps = true;
                    act->bulk_out_rx = true;
                    start_ep0_status_in(dev, act);
                } else if (w_value == 0U) {
                    dev->configured = false;
                    reset_bot_transfer(dev);
                    act->close_bulk_eps = true;
                    start_ep0_status_in(dev, act);
                } else {
                    stall_ep0(dev, act);
                }
                return;

            case USB_REQ_GET_CONFIGURATION:
                if ((bm_req & 0x80U) == 0U || w_value != 0U ||
                    w_index != 0U || w_length != 1U) {
                    stall_ep0(dev, act);
                    return;
                }
                dev->ep0_buf[0] = dev->configured ? 1U : 0U;
                start_ep0_in(dev, 1U, w_length, act);
                return;

            case USB_REQ_GET_STATUS:
                if ((bm_req & 0x80U) == 0U || w_value != 0U ||
                    w_index != 0U || w_length != 2U) {
                    stall_ep0(dev, act);
                    return;
                }
                dev->ep0_buf[0] = 0x01U; /* Self-powered */
                dev->ep0_buf[1] = 0x00U;
                start_ep0_in(dev, 2U, w_length, act);
                return;

            default:
                stall_ep0(dev, act);
                return;
            }
        } else if (recipient == 0x01U) {
            /* Interface 0 requests */
            if (w_index != 0U) {
                stall_ep0(dev, act);
                return;
            }
            if (b_req == USB_REQ_GET_STATUS && (bm_req & 0x80U) != 0U &&
                w_value == 0U && w_length == 2U) {
                dev->ep0_buf[0] = 0x00U;
                dev->ep0_buf[1] = 0x00U;
                start_ep0_in(dev, 2U, w_length, act);
                return;
            }
            if (b_req == USB_REQ_GET_INTERFACE && (bm_req & 0x80U) != 0U &&
                dev->configured && w_value == 0U && w_length == 1U) {
                dev->ep0_buf[0] = 0x00U;
                start_ep0_in(dev, 1U, w_length, act);
                return;
            }
            if (b_req == USB_REQ_SET_INTERFACE && (bm_req & 0x80U) == 0U &&
                dev->configured && w_value == 0U && w_length == 0U) {
                start_ep0_status_in(dev, act);
                return;
            }
            stall_ep0(dev, act);
            return;
        } else if (recipient == 0x02U) {
            /* Endpoint requests */
            uint8_t ep_addr = (uint8_t)(w_index & 0xFFU);

            if (b_req == USB_REQ_GET_STATUS && (bm_req & 0x80U) != 0U &&
                w_value == 0U && w_length == 2U) {
                if (ep_addr == 0x00U || ep_addr == 0x80U) {
                    dev->ep0_buf[0] = 0x00U;
                } else if (dev->configured && ep_addr == USB_EP_BULK_IN) {
                    dev->ep0_buf[0] = dev->ep_in_stalled ? 0x01U : 0x00U;
                } else if (dev->configured && ep_addr == USB_EP_BULK_OUT) {
                    dev->ep0_buf[0] = dev->ep_out_stalled ? 0x01U : 0x00U;
                } else {
                    stall_ep0(dev, act);
                    return;
                }
                dev->ep0_buf[1] = 0x00U;
                start_ep0_in(dev, 2U, w_length, act);
                return;
            }

            if ((bm_req & 0x80U) == 0U && w_value == USB_FEATURE_EP_HALT && w_length == 0U) {
                if (!dev->configured ||
                    (ep_addr != USB_EP_BULK_IN && ep_addr != USB_EP_BULK_OUT)) {
                    if (b_req == USB_REQ_CLEAR_FEATURE &&
                        (ep_addr == 0x00U || ep_addr == 0x80U)) {
                        start_ep0_status_in(dev, act);
                        return;
                    }
                    stall_ep0(dev, act);
                    return;
                }

                if (b_req == USB_REQ_SET_FEATURE) {
                    if (ep_addr == USB_EP_BULK_IN) {
                        dev->ep_in_stalled = true;
                        act->stall_bulk_in = true;
                    } else {
                        dev->ep_out_stalled = true;
                        dev->bulk_out_armed = false;
                        act->stall_bulk_out = true;
                    }
                    start_ep0_status_in(dev, act);
                    return;
                }

                if (b_req == USB_REQ_CLEAR_FEATURE) {
                    /* BOT 1.0 §6.6.1: when wedged, keep Bulk pipes stalled until BOT Reset */
                    if (dev->wedged) {
                        if (ep_addr == USB_EP_BULK_IN) {
                            act->stall_bulk_in = true;
                        } else {
                            act->stall_bulk_out = true;
                        }
                        start_ep0_status_in(dev, act);
                        return;
                    }

                    if (ep_addr == USB_EP_BULK_IN) {
                        dev->ep_in_stalled = false;
                        act->clear_stall_bulk_in = true;
                        if (dev->bot_state == USB_BOT_WAIT_IN_CLEAR_STALL) {
                            queue_csw_now(dev, act);
                        }
                    } else {
                        dev->ep_out_stalled = false;
                        act->clear_stall_bulk_out = true;
                        if (dev->bot_state == USB_BOT_IDLE && !dev->bulk_out_armed) {
                            dev->bulk_out_armed = true;
                            act->bulk_out_rx = true;
                        }
                    }
                    start_ep0_status_in(dev, act);
                    return;
                }
            }

            stall_ep0(dev, act);
            return;
        }
    } else if (req_type == 0x20U && recipient == 0x01U) {
        /* MSC Class-Specific Interface Requests */
        if (!dev->configured || w_index != 0U) {
            stall_ep0(dev, act);
            return;
        }
        if (b_req == USB_MSC_REQ_GET_MAX_LUN && bm_req == 0xA1U &&
            w_value == 0U && w_length == 1U) {
            dev->ep0_buf[0] = 0x00U;
            start_ep0_in(dev, 1U, w_length, act);
            return;
        }
        if (b_req == USB_MSC_REQ_BOT_RESET && bm_req == 0x21U &&
            w_value == 0U && w_length == 0U) {
            reset_bot_transfer(dev);
            dev->bulk_out_armed = true;
            act->clear_stall_bulk_in = true;
            act->clear_stall_bulk_out = true;
            act->bulk_out_rx = true;
            start_ep0_status_in(dev, act);
            return;
        }
    }

    stall_ep0(dev, act);
}

void usb_bot_on_ep_in_sent(UsbBotDevice *dev, uint8_t ep_num, UsbBotAction *action)
{
    UsbBotAction local_act;
    UsbBotAction *act = action != NULL ? action : &local_act;
    uint8_t idx = (uint8_t)(ep_num & 0x7FU);

    clear_action(act);
    if (dev == NULL) {
        return;
    }

    if (idx == 0U) {
        if (dev->ep0_state == USB_EP0_DATA_IN) {
            if (dev->ep0_offset < dev->ep0_total) {
                uint16_t rem = (uint16_t)(dev->ep0_total - dev->ep0_offset);
                uint16_t chunk = rem > USB_MSC_EP0_MPS ? USB_MSC_EP0_MPS : rem;

                act->ep0_tx = true;
                act->ep0_tx_buf = &dev->ep0_buf[dev->ep0_offset];
                act->ep0_tx_len = chunk;
                dev->ep0_offset = (uint16_t)(dev->ep0_offset + chunk);
            } else if (dev->ep0_need_zlp) {
                dev->ep0_need_zlp = false;
                act->ep0_tx = true;
                act->ep0_tx_buf = NULL;
                act->ep0_tx_len = 0U;
            } else {
                dev->ep0_state = USB_EP0_STATUS_OUT;
                act->ep0_rx_status = true;
            }
        } else if (dev->ep0_state == USB_EP0_STATUS_IN) {
            dev->ep0_state = USB_EP0_IDLE;
            act->ep0_arm_setup = true;
        }
        return;
    }

    if (idx != 1U || !dev->configured || dev->wedged) {
        return;
    }

    if (dev->bot_state == USB_BOT_DATA_IN) {
        if (dev->buf_offset < dev->buf_len) {
            uint16_t rem = (uint16_t)(dev->buf_len - dev->buf_offset);
            uint16_t chunk = rem > USB_MSC_BULK_MPS ? USB_MSC_BULK_MPS : rem;

            act->bulk_in_tx = true;
            act->bulk_in_buf = &dev->data_buf[dev->buf_offset];
            act->bulk_in_len = chunk;
            dev->buf_offset = (uint16_t)(dev->buf_offset + chunk);
            dev->cbw_bytes_done += chunk;
        } else if (dev->xfer_blocks_rem > 0U) {
            dev->chunk_sectors = dev->xfer_blocks_rem > USB_MSC_BUF_SECTORS
                                     ? USB_MSC_BUF_SECTORS
                                     : dev->xfer_blocks_rem;
            dev->buf_offset = 0U;
            dev->buf_len = 0U;
            dev->bot_state = USB_BOT_READ_WAIT_DISK;
            dev->disk_op = USB_BOT_DISK_READ;
            dev->disk_lba = dev->xfer_lba;
            dev->disk_sectors = dev->chunk_sectors;
        } else {
            uint32_t residue = dev->cbw_data_len > dev->cbw_bytes_done
                                   ? (dev->cbw_data_len - dev->cbw_bytes_done)
                                   : 0U;
            build_csw(dev, USB_BOT_CSW_PASSED, residue);
            if (residue > 0U) {
                dev->ep_in_stalled = true;
                dev->bot_state = USB_BOT_WAIT_IN_CLEAR_STALL;
                act->stall_bulk_in = true;
            } else {
                queue_csw_now(dev, act);
            }
        }
    } else if (dev->bot_state == USB_BOT_CSW_IN) {
        if (dev->csw_status == USB_BOT_CSW_PHASE_ERROR) {
            enter_wedge(dev, act);
        } else {
            dev->bot_state = USB_BOT_IDLE;
            if (!dev->ep_out_stalled) {
                dev->bulk_out_armed = true;
                act->bulk_out_rx = true;
            }
        }
    }
}

void usb_bot_on_ep_out_received(UsbBotDevice *dev, uint8_t ep_num,
                                const uint8_t *data, uint32_t len,
                                UsbBotAction *action)
{
    UsbBotAction local_act;
    UsbBotAction *act = action != NULL ? action : &local_act;
    uint8_t idx = (uint8_t)(ep_num & 0x7FU);

    clear_action(act);
    if (dev == NULL) {
        return;
    }

    if (idx == 0U) {
        if (dev->ep0_state == USB_EP0_STATUS_OUT) {
            dev->ep0_state = USB_EP0_IDLE;
            act->ep0_arm_setup = true;
        }
        return;
    }

    if (idx != 1U) {
        return;
    }
    dev->bulk_out_armed = false;

    if (!dev->configured || dev->wedged || dev->ep_out_stalled) {
        return;
    }

    if (dev->bot_state == USB_BOT_IDLE) {
        if (data == NULL) {
            enter_wedge(dev, act);
            return;
        }
        handle_cbw(dev, data, len, act);
        return;
    }

    if (dev->bot_state == USB_BOT_DATA_OUT) {
        uint32_t rem_chunk = (uint32_t)(dev->buf_len - dev->buf_offset);

        if (data == NULL || len == 0U || len > rem_chunk ||
            (len < USB_MSC_BULK_MPS && len < rem_chunk)) {
            finish_phase_error(dev, act);
            return;
        }

        memcpy(&dev->data_buf[dev->buf_offset], data, len);
        dev->buf_offset = (uint16_t)(dev->buf_offset + len);
        dev->cbw_bytes_done += len;

        if (dev->buf_offset < dev->buf_len) {
            dev->bulk_out_armed = true;
            act->bulk_out_rx = true;
        } else {
            dev->bot_state = USB_BOT_WRITE_WAIT_DISK;
            dev->disk_op = USB_BOT_DISK_WRITE;
            dev->disk_lba = dev->xfer_lba;
            dev->disk_sectors = dev->chunk_sectors;
        }
    }
}

bool usb_bot_pending_disk_op(UsbBotDevice *dev, UsbBotDiskOp *op,
                             uint32_t *lba, uint32_t *sectors,
                             uint8_t **buffer)
{
    if (dev == NULL || dev->disk_op == USB_BOT_DISK_NONE) {
        return false;
    }
    if (op != NULL) {
        *op = dev->disk_op;
    }
    if (lba != NULL) {
        *lba = dev->disk_lba;
    }
    if (sectors != NULL) {
        *sectors = dev->disk_sectors;
    }
    if (buffer != NULL) {
        *buffer = dev->data_buf;
    }
    return true;
}

void usb_bot_complete_disk_op(UsbBotDevice *dev, bool ok, UsbBotAction *action)
{
    UsbBotAction local_act;
    UsbBotAction *act = action != NULL ? action : &local_act;
    UsbBotDiskOp completed;

    clear_action(act);
    if (dev == NULL || dev->disk_op == USB_BOT_DISK_NONE) {
        return;
    }

    completed = dev->disk_op;
    dev->disk_op = USB_BOT_DISK_NONE;

    if (completed == USB_BOT_DISK_READ && dev->bot_state == USB_BOT_READ_WAIT_DISK) {
        if (!ok) {
            uint32_t residue = dev->cbw_data_len > dev->cbw_bytes_done
                                   ? (dev->cbw_data_len - dev->cbw_bytes_done)
                                   : 0U;
            dev->io_errors++;
            set_sense(dev, SCSI_SK_MEDIUM_ERROR, SCSI_ASC_READ_ERROR, 0U);
            build_csw(dev, USB_BOT_CSW_FAILED, residue);
            if (residue > 0U) {
                dev->ep_in_stalled = true;
                dev->bot_state = USB_BOT_WAIT_IN_CLEAR_STALL;
                act->stall_bulk_in = true;
            } else {
                queue_csw_now(dev, act);
            }
            return;
        }

        dev->read_sectors += dev->chunk_sectors;
        dev->xfer_lba += dev->chunk_sectors;
        dev->xfer_blocks_rem = (uint16_t)(dev->xfer_blocks_rem - dev->chunk_sectors);
        dev->buf_len = (uint16_t)(dev->chunk_sectors * USB_MSC_SECTOR_BYTES);
        dev->buf_offset = USB_MSC_BULK_MPS;
        dev->cbw_bytes_done += USB_MSC_BULK_MPS;
        dev->bot_state = USB_BOT_DATA_IN;
        act->bulk_in_tx = true;
        act->bulk_in_buf = dev->data_buf;
        act->bulk_in_len = USB_MSC_BULK_MPS;
    } else if (completed == USB_BOT_DISK_WRITE && dev->bot_state == USB_BOT_WRITE_WAIT_DISK) {
        if (!ok) {
            uint32_t residue = dev->cbw_data_len > dev->cbw_bytes_done
                                   ? (dev->cbw_data_len - dev->cbw_bytes_done)
                                   : 0U;
            dev->io_errors++;
            set_sense(dev, SCSI_SK_MEDIUM_ERROR, SCSI_ASC_WRITE_FAULT, 0U);
            build_csw(dev, USB_BOT_CSW_FAILED, residue);
            if (residue > 0U) {
                dev->ep_out_stalled = true;
                act->stall_bulk_out = true;
            }
            queue_csw_now(dev, act);
            return;
        }

        dev->write_sectors += dev->chunk_sectors;
        dev->xfer_lba += dev->chunk_sectors;
        dev->xfer_blocks_rem = (uint16_t)(dev->xfer_blocks_rem - dev->chunk_sectors);

        if (dev->xfer_blocks_rem > 0U) {
            dev->chunk_sectors = dev->xfer_blocks_rem > USB_MSC_BUF_SECTORS
                                     ? USB_MSC_BUF_SECTORS
                                     : dev->xfer_blocks_rem;
            dev->buf_offset = 0U;
            dev->buf_len = (uint16_t)(dev->chunk_sectors * USB_MSC_SECTOR_BYTES);
            dev->bot_state = USB_BOT_DATA_OUT;
            dev->bulk_out_armed = true;
            act->bulk_out_rx = true;
        } else {
            uint32_t residue = dev->cbw_data_len > dev->cbw_bytes_done
                                   ? (dev->cbw_data_len - dev->cbw_bytes_done)
                                   : 0U;
            set_sense(dev, SCSI_SK_NO_SENSE, SCSI_ASC_NONE, 0U);
            build_csw(dev, USB_BOT_CSW_PASSED, residue);
            if (residue > 0U) {
                dev->ep_out_stalled = true;
                act->stall_bulk_out = true;
            }
            queue_csw_now(dev, act);
        }
    }
}
