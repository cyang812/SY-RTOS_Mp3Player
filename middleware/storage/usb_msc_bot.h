#ifndef PLAYER_USB_MSC_BOT_H
#define PLAYER_USB_MSC_BOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USB_MSC_SECTOR_BYTES 512U
#define USB_MSC_BUF_SECTORS  8U
#define USB_MSC_BUF_BYTES    (USB_MSC_SECTOR_BYTES * USB_MSC_BUF_SECTORS)
#define USB_MSC_EP0_MPS      64U
#define USB_MSC_BULK_MPS     64U

#define USB_BOT_CBW_LEN      31U
#define USB_BOT_CSW_LEN      13U

#define USB_BOT_CSW_PASSED      0U
#define USB_BOT_CSW_FAILED      1U
#define USB_BOT_CSW_PHASE_ERROR 2U

typedef enum {
    USB_BOT_DISK_NONE = 0,
    USB_BOT_DISK_READ = 1,
    USB_BOT_DISK_WRITE = 2
} UsbBotDiskOp;

typedef enum {
    USB_EP0_IDLE = 0,
    USB_EP0_DATA_IN = 1,
    USB_EP0_STATUS_OUT = 2,
    USB_EP0_STATUS_IN = 3
} UsbEp0State;

typedef enum {
    USB_BOT_IDLE = 0,
    USB_BOT_DATA_IN = 1,
    USB_BOT_DATA_OUT = 2,
    USB_BOT_READ_WAIT_DISK = 3,
    USB_BOT_WRITE_WAIT_DISK = 4,
    USB_BOT_WAIT_IN_CLEAR_STALL = 5,
    USB_BOT_CSW_IN = 6,
    USB_BOT_WEDGED = 7
} UsbBotState;

typedef struct {
    bool set_address;
    uint8_t address;

    bool open_bulk_eps;
    bool close_bulk_eps;

    bool ep0_stall;
    bool ep0_tx;
    const uint8_t *ep0_tx_buf;
    uint16_t ep0_tx_len;
    bool ep0_rx_status;
    bool ep0_arm_setup;

    bool stall_bulk_in;
    bool stall_bulk_out;
    bool clear_stall_bulk_in;
    bool clear_stall_bulk_out;

    bool bulk_in_tx;
    const uint8_t *bulk_in_buf;
    uint16_t bulk_in_len;

    bool bulk_out_rx;
} UsbBotAction;

typedef struct {
    bool configured;
    bool media_present;
    bool ejected;
    uint32_t block_count;
    uint32_t read_sectors;
    uint32_t write_sectors;
    uint32_t io_errors;
    uint32_t reset_epoch;

    /* Internal USB Chapter-9, BOT, SCSI sense, and 4 KiB sector staging state */
    uint8_t address;
    bool wedged;
    bool ep_in_stalled;
    bool ep_out_stalled;
    bool bulk_out_armed;

    UsbEp0State ep0_state;
    bool ep0_need_zlp;
    uint16_t ep0_offset;
    uint16_t ep0_total;
    uint8_t ep0_buf[128];

    UsbBotState bot_state;
    uint32_t cbw_tag;
    uint32_t cbw_data_len;
    uint32_t cbw_bytes_done;
    uint8_t cbw_flags;

    uint8_t sense_key;
    uint8_t sense_asc;
    uint8_t sense_ascq;

    uint8_t csw_status;
    uint8_t csw_buf[16];

    uint32_t xfer_lba;
    uint16_t xfer_blocks_rem;
    uint16_t chunk_sectors;
    uint16_t buf_offset;
    uint16_t buf_len;

    UsbBotDiskOp disk_op;
    uint32_t disk_lba;
    uint32_t disk_sectors;

    uint8_t data_buf[USB_MSC_BUF_BYTES];
} UsbBotDevice;

void usb_bot_init(UsbBotDevice *dev, uint32_t block_count, bool media_present);
void usb_bot_set_media(UsbBotDevice *dev, uint32_t block_count, bool media_present);
void usb_bot_on_bus_reset(UsbBotDevice *dev, UsbBotAction *action);
void usb_bot_on_setup(UsbBotDevice *dev, const uint8_t setup[8], UsbBotAction *action);
void usb_bot_on_ep_in_sent(UsbBotDevice *dev, uint8_t ep_num, UsbBotAction *action);
void usb_bot_on_ep_out_received(UsbBotDevice *dev, uint8_t ep_num,
                                const uint8_t *data, uint32_t len,
                                UsbBotAction *action);
bool usb_bot_pending_disk_op(UsbBotDevice *dev, UsbBotDiskOp *op,
                             uint32_t *lba, uint32_t *sectors,
                             uint8_t **buffer);
void usb_bot_complete_disk_op(UsbBotDevice *dev, bool ok, UsbBotAction *action);

#endif
