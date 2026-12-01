#ifndef PLAYER_USB_MSC_DEVICE_H
#define PLAYER_USB_MSC_DEVICE_H

#include <stdbool.h>
#include <stdint.h>
#include "usb_msc_bot.h"

typedef struct {
    bool active;
    bool configured;
    bool ejected;
    bool media_present;
    uint32_t block_count;
    uint32_t read_sectors;
    uint32_t write_sectors;
    uint32_t io_errors;
} UsbMscStatus;

typedef void (*UsbMscNotify)(void *context);

bool usb_msc_device_start(uint32_t block_count, bool media_present,
                          UsbMscNotify notify, void *context);
void usb_msc_device_stop(void);
bool usb_msc_device_pending_io(UsbBotDiskOp *op, uint32_t *lba,
                               uint32_t *sectors, uint8_t **buffer);
void usb_msc_device_complete_io(bool ok);
void usb_msc_device_get_status(UsbMscStatus *status);
void usb_msc_device_irq(void);

#endif
