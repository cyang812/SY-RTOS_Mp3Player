#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "usb_msc_bot.h"

#define RAM_DISK_SECTORS 64U
#define RAM_DISK_BYTES   (RAM_DISK_SECTORS * USB_MSC_SECTOR_BYTES)

static uint8_t ram_disk[RAM_DISK_BYTES];
static uint32_t next_tag = 0x10203040UL;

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

static void make_setup(uint8_t setup[8], uint8_t bm_req, uint8_t b_req,
                       uint16_t w_value, uint16_t w_index, uint16_t w_length)
{
    setup[0] = bm_req;
    setup[1] = b_req;
    setup[2] = (uint8_t)(w_value & 0xFFU);
    setup[3] = (uint8_t)(w_value >> 8);
    setup[4] = (uint8_t)(w_index & 0xFFU);
    setup[5] = (uint8_t)(w_index >> 8);
    setup[6] = (uint8_t)(w_length & 0xFFU);
    setup[7] = (uint8_t)(w_length >> 8);
}

static size_t control_in(UsbBotDevice *dev, uint8_t bm_req, uint8_t b_req,
                         uint16_t w_value, uint16_t w_index, uint16_t w_length,
                         uint8_t *out_buf, size_t out_cap, bool *stalled)
{
    uint8_t setup[8];
    UsbBotAction act;
    size_t total = 0U;

    make_setup(setup, bm_req, b_req, w_value, w_index, w_length);
    usb_bot_on_setup(dev, setup, &act);
    if (act.ep0_stall) {
        if (stalled != NULL) {
            *stalled = true;
        }
        return 0U;
    }
    if (stalled != NULL) {
        *stalled = false;
    }
    assert(act.ep0_tx);
    while (act.ep0_tx) {
        assert(act.ep0_tx_len <= USB_MSC_EP0_MPS);
        assert(total + act.ep0_tx_len <= out_cap);
        if (act.ep0_tx_len > 0U) {
            assert(act.ep0_tx_buf != NULL);
            memcpy(out_buf + total, act.ep0_tx_buf, act.ep0_tx_len);
            total += act.ep0_tx_len;
        }
        usb_bot_on_ep_in_sent(dev, 0U, &act);
    }
    assert(act.ep0_rx_status);
    usb_bot_on_ep_out_received(dev, 0U, NULL, 0U, &act);
    assert(act.ep0_arm_setup);
    return total;
}

static void control_nodata(UsbBotDevice *dev, uint8_t bm_req, uint8_t b_req,
                           uint16_t w_value, uint16_t w_index,
                           UsbBotAction *first_act)
{
    uint8_t setup[8];
    UsbBotAction act;
    UsbBotAction *out = first_act != NULL ? first_act : &act;

    make_setup(setup, bm_req, b_req, w_value, w_index, 0U);
    usb_bot_on_setup(dev, setup, out);
    if (!out->ep0_stall) {
        assert(out->ep0_tx && out->ep0_tx_len == 0U);
        usb_bot_on_ep_in_sent(dev, 0U, &act);
    }
}

static uint32_t build_cbw(uint8_t cbw[USB_BOT_CBW_LEN], uint32_t xfer_len,
                          uint8_t flags, uint8_t lun,
                          const uint8_t *cdb, uint8_t cdb_len)
{
    uint32_t tag = ++next_tag;

    memset(cbw, 0, USB_BOT_CBW_LEN);
    cbw[0] = 'U';
    cbw[1] = 'S';
    cbw[2] = 'B';
    cbw[3] = 'C';
    write_le32(&cbw[4], tag);
    write_le32(&cbw[8], xfer_len);
    cbw[12] = flags;
    cbw[13] = lun;
    cbw[14] = cdb_len;
    if (cdb != NULL && cdb_len > 0U) {
        memcpy(&cbw[15], cdb, cdb_len);
    }
    return tag;
}

static void verify_csw(const uint8_t *buf, uint16_t len, uint32_t expected_tag,
                       uint8_t expected_status, uint32_t expected_residue)
{
    assert(len == USB_BOT_CSW_LEN);
    assert(buf != NULL);
    assert(memcmp(buf, "USBS", 4U) == 0);
    assert(read_le32(&buf[4]) == expected_tag);
    assert(read_le32(&buf[8]) == expected_residue);
    assert(buf[12] == expected_status);
}

static uint8_t scsi_nodata(UsbBotDevice *dev, const uint8_t *cdb, uint8_t cdb_len)
{
    uint8_t cbw[USB_BOT_CBW_LEN];
    UsbBotAction act;
    uint32_t tag = build_cbw(cbw, 0U, 0x00U, 0U, cdb, cdb_len);
    uint8_t status;

    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(act.bulk_in_tx && act.bulk_in_len == USB_BOT_CSW_LEN);
    assert(memcmp(act.bulk_in_buf, "USBS", 4U) == 0);
    assert(read_le32(&act.bulk_in_buf[4]) == tag);
    assert(read_le32(&act.bulk_in_buf[8]) == 0U);
    status = act.bulk_in_buf[12];
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    if (status != USB_BOT_CSW_PHASE_ERROR) {
        assert(act.bulk_out_rx);
    }
    return status;
}

static uint8_t scsi_data_in_meta(UsbBotDevice *dev, const uint8_t *cdb, uint8_t cdb_len,
                                 uint32_t cbw_len, uint8_t *rx_buf, size_t *rx_len_out)
{
    uint8_t cbw[USB_BOT_CBW_LEN];
    UsbBotAction act;
    uint32_t tag = build_cbw(cbw, cbw_len, 0x80U, 0U, cdb, cdb_len);
    size_t total = 0U;
    uint8_t status;

    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    while (act.bulk_in_tx && dev->bot_state != USB_BOT_CSW_IN) {
        assert(act.bulk_in_len <= USB_MSC_BULK_MPS);
        memcpy(rx_buf + total, act.bulk_in_buf, act.bulk_in_len);
        total += act.bulk_in_len;
        usb_bot_on_ep_in_sent(dev, 1U, &act);
    }
    if (act.stall_bulk_in) {
        UsbBotAction clr_act;
        control_nodata(dev, 0x02U, 0x01U, 0x0000U, 0x81U, &clr_act);
        assert(clr_act.clear_stall_bulk_in);
        act = clr_act;
    }
    assert(act.bulk_in_tx && act.bulk_in_len == USB_BOT_CSW_LEN);
    assert(memcmp(act.bulk_in_buf, "USBS", 4U) == 0);
    assert(read_le32(&act.bulk_in_buf[4]) == tag);
    assert(read_le32(&act.bulk_in_buf[8]) == cbw_len - (uint32_t)total);
    status = act.bulk_in_buf[12];
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(act.bulk_out_rx);
    if (rx_len_out != NULL) {
        *rx_len_out = total;
    }
    return status;
}

static void assert_sense(UsbBotDevice *dev, uint8_t expected_sk,
                         uint8_t expected_asc, uint8_t expected_ascq)
{
    uint8_t cdb[6] = {0x03U, 0U, 0U, 0U, 18U, 0U};
    uint8_t sense[32];
    size_t sense_len = 0U;
    uint8_t status = scsi_data_in_meta(dev, cdb, 6U, 18U, sense, &sense_len);

    assert(status == USB_BOT_CSW_PASSED);
    assert(sense_len == 18U);
    assert(sense[0] == 0x70U);
    assert((sense[2] & 0x0FU) == expected_sk);
    assert(sense[7] == 10U);
    assert(sense[12] == expected_asc);
    assert(sense[13] == expected_ascq);
}

static void test_enumeration_and_class_requests(UsbBotDevice *dev)
{
    UsbBotAction act;
    uint8_t desc[128];
    bool stalled = false;
    size_t len;
    size_t i;
    uint32_t hex_chars = 0U;

    usb_bot_init(dev, RAM_DISK_SECTORS, true);
    assert(sizeof(dev->csw_buf) == 16U);
    assert(dev->reset_epoch == 1U);
    assert(!dev->configured && dev->media_present && !dev->ejected);
    assert(dev->block_count == RAM_DISK_SECTORS);

    usb_bot_on_bus_reset(dev, &act);
    assert(dev->reset_epoch == 2U);
    assert(act.close_bulk_eps);
    assert(!dev->configured);

    /* Initial 8-byte Device Descriptor probe + full 18-byte Device Descriptor */
    len = control_in(dev, 0x80U, 0x06U, 0x0100U, 0x0000U, 8U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 8U && desc[0] == 18U && desc[1] == 0x01U && desc[7] == 64U);

    len = control_in(dev, 0x80U, 0x06U, 0x0100U, 0x0000U, 64U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 18U);
    assert(desc[0] == 18U && desc[1] == 0x01U);
    assert(desc[2] == 0x00U && desc[3] == 0x02U); /* USB 2.00 */
    assert(desc[7] == USB_MSC_EP0_MPS);
    assert(desc[14] == 1U && desc[15] == 2U && desc[16] == 3U && desc[17] == 1U);

    /* SET_ADDRESS(7) */
    control_nodata(dev, 0x00U, 0x05U, 7U, 0U, &act);
    assert(!act.ep0_stall && act.set_address && act.address == 7U);

    /* Configuration Descriptor (9-byte header then full 32-byte bundle) */
    len = control_in(dev, 0x80U, 0x06U, 0x0200U, 0x0000U, 9U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 9U && desc[1] == 0x02U && desc[2] == 32U && desc[3] == 0U);

    len = control_in(dev, 0x80U, 0x06U, 0x0200U, 0x0000U, 255U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 32U);
    assert(desc[9 + 1] == 0x04U);  /* Interface descriptor */
    assert(desc[9 + 5] == 0x08U);  /* Mass Storage class */
    assert(desc[9 + 6] == 0x06U);  /* Transparent SCSI */
    assert(desc[9 + 7] == 0x50U);  /* Bulk-Only Transport */

    /* String Descriptors 0..3 */
    len = control_in(dev, 0x80U, 0x06U, 0x0300U, 0x0000U, 255U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 4U && desc[0] == 4U && desc[1] == 0x03U &&
           desc[2] == 0x09U && desc[3] == 0x04U);

    len = control_in(dev, 0x80U, 0x06U, 0x0301U, 0x0409U, 255U, desc, sizeof(desc), &stalled);
    assert(!stalled && len >= 4U && desc[0] == len && desc[1] == 0x03U && (len % 2U) == 0U);

    len = control_in(dev, 0x80U, 0x06U, 0x0302U, 0x0409U, 255U, desc, sizeof(desc), &stalled);
    assert(!stalled && len >= 4U && desc[0] == len && desc[1] == 0x03U && (len % 2U) == 0U);

    /* BOT 1.0 §4.1.1: Serial Number string >= 12 uppercase hex digits */
    len = control_in(dev, 0x80U, 0x06U, 0x0303U, 0x0409U, 255U, desc, sizeof(desc), &stalled);
    assert(!stalled && len >= 26U && desc[0] == len && desc[1] == 0x03U && (len % 2U) == 0U);
    for (i = 2U; i < len; i += 2U) {
        uint8_t ch = desc[i];
        assert(desc[i + 1U] == 0U);
        assert((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'));
        hex_chars++;
    }
    assert(hex_chars >= 12U);

    /* Unknown String 4 and DeviceQualifier (0x06) MUST STALL EP0 */
    (void)control_in(dev, 0x80U, 0x06U, 0x0304U, 0x0409U, 255U, desc, sizeof(desc), &stalled);
    assert(stalled);
    (void)control_in(dev, 0x80U, 0x06U, 0x0600U, 0x0000U, 10U, desc, sizeof(desc), &stalled);
    assert(stalled);

    /* GET_CONFIGURATION (0 before configure, 1 after SET_CONFIGURATION(1)) */
    len = control_in(dev, 0x80U, 0x08U, 0U, 0U, 1U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 1U && desc[0] == 0U);

    control_nodata(dev, 0x00U, 0x09U, 1U, 0U, &act);
    assert(dev->reset_epoch == 3U);
    assert(!act.ep0_stall && dev->configured && act.open_bulk_eps && act.bulk_out_rx);

    len = control_in(dev, 0x80U, 0x08U, 0U, 0U, 1U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 1U && desc[0] == 1U);

    /* GET_STATUS & GET_INTERFACE & SET_INTERFACE */
    len = control_in(dev, 0x80U, 0x00U, 0U, 0U, 2U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 2U && desc[0] == 1U && desc[1] == 0U);
    len = control_in(dev, 0x81U, 0x0AU, 0U, 0U, 1U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 1U && desc[0] == 0U);
    control_nodata(dev, 0x01U, 0x0BU, 0U, 0U, &act);
    assert(!act.ep0_stall);

    /* MSC Class GET_MAX_LUN -> 0x00 */
    len = control_in(dev, 0xA1U, 0xFEU, 0U, 0U, 1U, desc, sizeof(desc), &stalled);
    assert(!stalled && len == 1U && desc[0] == 0x00U);
}

static void test_scsi_discovery_and_no_media(UsbBotDevice *dev)
{
    uint8_t buf[64];
    size_t len = 0U;
    uint8_t status;

    /* Standard INQUIRY (36 B, removable RMB = 0x80) */
    {
        const uint8_t cdb[6] = {0x12U, 0x00U, 0x00U, 0x00U, 36U, 0x00U};
        status = scsi_data_in_meta(dev, cdb, 6U, 36U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 36U);
        assert(buf[0] == 0x00U && (buf[1] & 0x80U) != 0U && buf[4] == 31U);
    }

    /* INQUIRY EVPD 0x00 (Supported VPD Pages) & EVPD 0x80 (Unit Serial Number) */
    {
        const uint8_t vpd0[6] = {0x12U, 0x01U, 0x00U, 0x00U, 32U, 0x00U};
        const uint8_t vpd80[6] = {0x12U, 0x01U, 0x80U, 0x00U, 32U, 0x00U};
        const uint8_t vpd_bad[6] = {0x12U, 0x01U, 0x99U, 0x00U, 32U, 0x00U};

        status = scsi_data_in_meta(dev, vpd0, 6U, 32U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 6U);
        assert(buf[1] == 0x00U && buf[3] == 2U && buf[4] == 0x00U && buf[5] == 0x80U);

        status = scsi_data_in_meta(dev, vpd80, 6U, 32U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len >= 16U && buf[1] == 0x80U);

        status = scsi_data_in_meta(dev, vpd_bad, 6U, 32U, buf, &len);
        assert(status == USB_BOT_CSW_FAILED && len == 0U);
        assert_sense(dev, 0x05U, 0x24U, 0x00U);
    }

    /* TEST_UNIT_READY: ready vs no-media (02/3A/00) */
    {
        const uint8_t tur[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};

        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_PASSED);
        usb_bot_set_media(dev, 0U, false);
        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_FAILED);
        assert_sense(dev, 0x02U, 0x3AU, 0x00U);

        usb_bot_set_media(dev, RAM_DISK_SECTORS, true);
        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_PASSED);
    }

    /* READ_FORMAT_CAPACITIES (0x23) */
    {
        const uint8_t rfc[10] = {0x23U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 12U, 0U};
        status = scsi_data_in_meta(dev, rfc, 10U, 12U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 12U);
        assert(buf[3] == 8U);
        assert(read_be32(&buf[4]) == RAM_DISK_SECTORS);
        assert(buf[8] == 0x02U);
        assert(buf[9] == 0x00U && buf[10] == 0x02U && buf[11] == 0x00U);
    }

    /* READ_CAPACITY_10 (0x25) */
    {
        const uint8_t rc10[10] = {0x25U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
        status = scsi_data_in_meta(dev, rc10, 10U, 8U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 8U);
        assert(read_be32(&buf[0]) == RAM_DISK_SECTORS - 1U);
        assert(read_be32(&buf[4]) == USB_MSC_SECTOR_BYTES);
    }

    /* MODE_SENSE_6 (0x1A) & MODE_SENSE_10 (0x5A) */
    {
        const uint8_t ms6[6] = {0x1AU, 0U, 0x3FU, 0U, 4U, 0U};
        const uint8_t ms10[10] = {0x5AU, 0U, 0x3FU, 0U, 0U, 0U, 0U, 0U, 8U, 0U};

        status = scsi_data_in_meta(dev, ms6, 6U, 4U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 4U && buf[0] == 3U && (buf[2] & 0x80U) == 0U);

        status = scsi_data_in_meta(dev, ms10, 10U, 8U, buf, &len);
        assert(status == USB_BOT_CSW_PASSED && len == 8U && buf[1] == 6U && (buf[3] & 0x80U) == 0U);
    }

    /* PREVENT_ALLOW_MEDIUM_REMOVAL, VERIFY_10, SYNCHRONIZE_CACHE_10, unsupported opcode */
    {
        const uint8_t pamr[6] = {0x1EU, 0U, 0U, 0U, 0U, 0U};
        const uint8_t ver10[10] = {0x2FU, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 4U, 0U};
        const uint8_t sync10[10] = {0x35U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
        const uint8_t bad[6] = {0x99U, 0U, 0U, 0U, 0U, 0U};

        assert(scsi_nodata(dev, pamr, 6U) == USB_BOT_CSW_PASSED);
        assert(scsi_nodata(dev, ver10, 10U) == USB_BOT_CSW_PASSED);
        assert(scsi_nodata(dev, sync10, 10U) == USB_BOT_CSW_PASSED);
        assert(scsi_nodata(dev, bad, 6U) == USB_BOT_CSW_FAILED);
        assert_sense(dev, 0x05U, 0x20U, 0x00U);
    }
}

static void test_16_sector_streaming_write_and_read(UsbBotDevice *dev)
{
    enum {
        START_LBA = 12U,
        XFER_SECTORS = 16U,
        XFER_BYTES = XFER_SECTORS * USB_MSC_SECTOR_BYTES
    };
    uint8_t tx_payload[XFER_BYTES];
    uint8_t rx_payload[XFER_BYTES];
    uint8_t cbw[USB_BOT_CBW_LEN];
    uint8_t cdb[10];
    UsbBotAction act;
    UsbBotDiskOp op;
    uint32_t lba = 0U;
    uint32_t sectors = 0U;
    uint8_t *buf = NULL;
    uint32_t tag;
    uint32_t write_ops = 0U;
    uint32_t read_ops = 0U;
    size_t offset = 0U;
    size_t i;

    memset(ram_disk, 0xA5, sizeof(ram_disk));
    for (i = 0U; i < XFER_BYTES; ++i) {
        tx_payload[i] = (uint8_t)((i * 37U + 19U) ^ (i >> 6));
    }

    /* 16-sector WRITE_10 (8,192 B > 4 KiB staging buffer) across 64 B FS packets */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2AU;
    write_be32(&cdb[2], START_LBA);
    cdb[7] = 0U;
    cdb[8] = XFER_SECTORS;
    tag = build_cbw(cbw, XFER_BYTES, 0x00U, 0U, cdb, 10U);

    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(act.bulk_out_rx);
    assert(!usb_bot_pending_disk_op(dev, &op, &lba, &sectors, &buf));

    while (offset < XFER_BYTES) {
        usb_bot_on_ep_out_received(dev, 1U, &tx_payload[offset], USB_MSC_BULK_MPS, &act);
        offset += USB_MSC_BULK_MPS;
        if ((offset % USB_MSC_BUF_BYTES) == 0U) {
            /* Buffer full (8 sectors): Bulk OUT held off while disk write executes */
            assert(!act.bulk_out_rx);
            assert(usb_bot_pending_disk_op(dev, &op, &lba, &sectors, &buf));
            assert(op == USB_BOT_DISK_WRITE);
            assert(lba == START_LBA + write_ops * USB_MSC_BUF_SECTORS);
            assert(sectors == USB_MSC_BUF_SECTORS);
            assert(buf != NULL);
            memcpy(&ram_disk[lba * USB_MSC_SECTOR_BYTES], buf, sectors * USB_MSC_SECTOR_BYTES);
            write_ops++;
            usb_bot_complete_disk_op(dev, true, &act);
            if (offset < XFER_BYTES) {
                assert(act.bulk_out_rx && !act.bulk_in_tx);
            }
        } else {
            assert(act.bulk_out_rx);
            assert(!usb_bot_pending_disk_op(dev, &op, &lba, &sectors, &buf));
        }
    }
    assert(write_ops == 2U);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_PASSED, 0U);
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(act.bulk_out_rx);
    assert(dev->write_sectors == 16U && dev->read_sectors == 0U && dev->io_errors == 0U);

    /* 16-sector READ_10 (8,192 B > 4 KiB staging buffer) across 64 B FS packets */
    memset(rx_payload, 0, sizeof(rx_payload));
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28U;
    write_be32(&cdb[2], START_LBA);
    cdb[7] = 0U;
    cdb[8] = XFER_SECTORS;
    tag = build_cbw(cbw, XFER_BYTES, 0x80U, 0U, cdb, 10U);

    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(!act.bulk_in_tx && !act.bulk_out_rx);

    offset = 0U;
    while (offset < XFER_BYTES) {
        assert(usb_bot_pending_disk_op(dev, &op, &lba, &sectors, &buf));
        assert(op == USB_BOT_DISK_READ);
        assert(lba == START_LBA + read_ops * USB_MSC_BUF_SECTORS);
        assert(sectors == USB_MSC_BUF_SECTORS);
        assert(buf != NULL);
        memcpy(buf, &ram_disk[lba * USB_MSC_SECTOR_BYTES], sectors * USB_MSC_SECTOR_BYTES);
        read_ops++;
        usb_bot_complete_disk_op(dev, true, &act);

        for (i = 0U; i < USB_MSC_BUF_BYTES / USB_MSC_BULK_MPS; ++i) {
            assert(act.bulk_in_tx && act.bulk_in_len == USB_MSC_BULK_MPS);
            memcpy(&rx_payload[offset], act.bulk_in_buf, USB_MSC_BULK_MPS);
            offset += USB_MSC_BULK_MPS;
            usb_bot_on_ep_in_sent(dev, 1U, &act);
        }
    }
    assert(read_ops == 2U);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_PASSED, 0U);
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(act.bulk_out_rx);

    assert(memcmp(tx_payload, rx_payload, XFER_BYTES) == 0);
    assert(memcmp(tx_payload, &ram_disk[START_LBA * USB_MSC_SECTOR_BYTES], XFER_BYTES) == 0);
    assert(dev->read_sectors == 16U && dev->write_sectors == 16U && dev->io_errors == 0U);
}

static void test_lba_overflow_phase_error_wedge_and_eject(UsbBotDevice *dev)
{
    uint8_t cbw[USB_BOT_CBW_LEN];
    uint8_t cdb[10];
    UsbBotAction act;
    UsbBotDiskOp op;
    uint32_t tag;

    /* 1. LBA == block_count on READ_10 -> 05/21/00 CSW_FAILED */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28U;
    write_be32(&cdb[2], RAM_DISK_SECTORS);
    cdb[8] = 1U;
    tag = build_cbw(cbw, USB_MSC_SECTOR_BYTES, 0x80U, 0U, cdb, 10U);
    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(!usb_bot_pending_disk_op(dev, &op, NULL, NULL, NULL));
    assert(act.stall_bulk_in);
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x81U, &act);
    assert(act.clear_stall_bulk_in);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_FAILED, USB_MSC_SECTOR_BYTES);
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(act.bulk_out_rx);
    assert_sense(dev, 0x05U, 0x21U, 0x00U);

    /* 2. LBA = UINT32_MAX, count = 2 (uint32_t wraparound check) on WRITE_10 -> 05/21/00 */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x2AU;
    write_be32(&cdb[2], UINT32_MAX);
    cdb[8] = 2U;
    tag = build_cbw(cbw, 2U * USB_MSC_SECTOR_BYTES, 0x00U, 0U, cdb, 10U);
    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(!usb_bot_pending_disk_op(dev, &op, NULL, NULL, NULL));
    assert(act.stall_bulk_out && act.bulk_in_tx);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_FAILED, 2U * USB_MSC_SECTOR_BYTES);
    {
        UsbBotAction clr_act;
        control_nodata(dev, 0x02U, 0x01U, 0U, 0x01U, &clr_act);
        assert(clr_act.clear_stall_bulk_out);
    }
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(act.bulk_out_rx);
    assert_sense(dev, 0x05U, 0x21U, 0x00U);

    /* 3. LBA = block_count - 1, count = 2 on READ_10 -> 05/21/00 */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28U;
    write_be32(&cdb[2], RAM_DISK_SECTORS - 1U);
    cdb[8] = 2U;
    tag = build_cbw(cbw, 2U * USB_MSC_SECTOR_BYTES, 0x80U, 0U, cdb, 10U);
    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    assert(!usb_bot_pending_disk_op(dev, &op, NULL, NULL, NULL));
    assert(act.stall_bulk_in);
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x81U, &act);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_FAILED, 2U * USB_MSC_SECTOR_BYTES);
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert_sense(dev, 0x05U, 0x21U, 0x00U);

    /* 4. BOT Phase Error (dCBWDataTransferLength = 0 on 1-sector READ_10):
     *    CSW_PHASE_ERROR -> wedged across CLEAR_FEATURE(HALT) -> BOT_MASS_STORAGE_RESET recovery */
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x28U;
    write_be32(&cdb[2], 0U);
    cdb[8] = 1U;
    tag = build_cbw(cbw, 0U, 0x80U, 0U, cdb, 10U);
    usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
    verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_PHASE_ERROR, 0U);
    usb_bot_on_ep_in_sent(dev, 1U, &act);
    assert(dev->wedged);
    assert(act.stall_bulk_in && act.stall_bulk_out && !act.bulk_out_rx);

    /* CLEAR_FEATURE(ENDPOINT_HALT) MUST NOT clear wedge before BOT_MASS_STORAGE_RESET */
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x81U, &act);
    assert(dev->wedged && !act.clear_stall_bulk_in && act.stall_bulk_in && !act.bulk_out_rx);
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x01U, &act);
    assert(dev->wedged && !act.clear_stall_bulk_out && act.stall_bulk_out && !act.bulk_out_rx);

    /* BOT_MASS_STORAGE_RESET (0x21 / 0xFF) clears wedge, clears stalls, and re-arms EP1 OUT */
    {
        uint32_t epoch_before = dev->reset_epoch;
        control_nodata(dev, 0x21U, 0xFFU, 0U, 0U, &act);
        assert(dev->reset_epoch == epoch_before + 1U);
    }
    assert(!dev->wedged && act.clear_stall_bulk_in && act.clear_stall_bulk_out && act.bulk_out_rx);

    /* Follow-up CLEAR_FEATURE(HALT) in BOT §5.3.4 Reset Recovery also succeeds cleanly */
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x81U, &act);
    assert(!dev->wedged && act.clear_stall_bulk_in);
    control_nodata(dev, 0x02U, 0x01U, 0U, 0x01U, &act);
    assert(!dev->wedged && act.clear_stall_bulk_out);

    /* Normal TEST_UNIT_READY succeeds after Reset Recovery */
    {
        const uint8_t tur[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};
        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_PASSED);
    }

    /* 5. START_STOP_UNIT (LoEj=1, Start=0 -> ejected == true, TUR -> 02/3A/00) */
    {
        const uint8_t eject_cdb[6] = {0x1BU, 0U, 0U, 0U, 0x02U, 0U};
        const uint8_t load_cdb[6]  = {0x1BU, 0U, 0U, 0U, 0x03U, 0U};
        const uint8_t tur[6] = {0x00U, 0U, 0U, 0U, 0U, 0U};

        assert(!dev->ejected);
        assert(scsi_nodata(dev, eject_cdb, 6U) == USB_BOT_CSW_PASSED);
        assert(dev->ejected);
        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_FAILED);
        assert_sense(dev, 0x02U, 0x3AU, 0x00U);

        assert(scsi_nodata(dev, load_cdb, 6U) == USB_BOT_CSW_PASSED);
        assert(!dev->ejected);
        assert(scsi_nodata(dev, tur, 6U) == USB_BOT_CSW_PASSED);
    }

    /* 6. Disk read/write failure propagation (03/11/00 & 03/03/00 + io_errors) */
    {
        uint8_t pkt[USB_MSC_BULK_MPS] = {0};
        uint32_t i;

        memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x28U;
        write_be32(&cdb[2], 0U);
        cdb[8] = 1U;
        tag = build_cbw(cbw, USB_MSC_SECTOR_BYTES, 0x80U, 0U, cdb, 10U);
        usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
        assert(usb_bot_pending_disk_op(dev, &op, NULL, NULL, NULL) && op == USB_BOT_DISK_READ);
        usb_bot_complete_disk_op(dev, false, &act);
        assert(dev->io_errors == 1U && act.stall_bulk_in);
        control_nodata(dev, 0x02U, 0x01U, 0U, 0x81U, &act);
        verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_FAILED, USB_MSC_SECTOR_BYTES);
        usb_bot_on_ep_in_sent(dev, 1U, &act);
        assert_sense(dev, 0x03U, 0x11U, 0x00U);

        memset(cdb, 0, sizeof(cdb));
        cdb[0] = 0x2AU;
        write_be32(&cdb[2], 0U);
        cdb[8] = 1U;
        tag = build_cbw(cbw, USB_MSC_SECTOR_BYTES, 0x00U, 0U, cdb, 10U);
        usb_bot_on_ep_out_received(dev, 1U, cbw, sizeof(cbw), &act);
        for (i = 0U; i < USB_MSC_SECTOR_BYTES / USB_MSC_BULK_MPS; ++i) {
            usb_bot_on_ep_out_received(dev, 1U, pkt, sizeof(pkt), &act);
        }
        assert(usb_bot_pending_disk_op(dev, &op, NULL, NULL, NULL) && op == USB_BOT_DISK_WRITE);
        usb_bot_complete_disk_op(dev, false, &act);
        assert(dev->io_errors == 2U);
        verify_csw(act.bulk_in_buf, act.bulk_in_len, tag, USB_BOT_CSW_FAILED, 0U);
        usb_bot_on_ep_in_sent(dev, 1U, &act);
        assert_sense(dev, 0x03U, 0x03U, 0x00U);
    }
}

int main(void)
{
    static UsbBotDevice dev;

    test_enumeration_and_class_requests(&dev);
    test_scsi_discovery_and_no_media(&dev);
    test_16_sector_streaming_write_and_read(&dev);
    test_lba_overflow_phase_error_wedge_and_eject(&dev);

    puts("PASS: usb_msc_bot Chapter-9, BOT 1.0, and Transparent SCSI engine verified");
    return 0;
}
