#include "usb_msc_device.h"
#include <string.h>
#include "stm32f7xx_hal.h"

#define USB_OTG_FS_IRQ_PRIORITY 6U
#define USB_FIFO_RX_WORDS       0x80U
#define USB_FIFO_TX0_WORDS      0x40U
#define USB_FIFO_TX1_WORDS      0x80U

static PCD_HandleTypeDef hpcd;
static UsbBotDevice bot;
static uint8_t bulk_rx_pkt[USB_MSC_BULK_MPS];
static UsbMscNotify notify_cb;
static void *notify_ctx;
static volatile bool device_active;
static bool io_in_flight;
static uint32_t io_claimed_epoch;
static bool deferred_ep1_rx;
static bool bulk_eps_open;
static bool msp_init_ok;

static void notify_pending_io(void)
{
    UsbBotDiskOp op;

    if (!io_in_flight &&
        usb_bot_pending_disk_op(&bot, &op, NULL, NULL, NULL) &&
        notify_cb != NULL) {
        notify_cb(notify_ctx);
    }
}

static void apply_bot_action(PCD_HandleTypeDef *pcd, const UsbBotAction *act)
{
    if (act->close_bulk_eps) {
        deferred_ep1_rx = false;
        if (bulk_eps_open) {
            (void)HAL_PCD_EP_Close(pcd, 0x81U);
            (void)HAL_PCD_EP_Close(pcd, 0x01U);
            bulk_eps_open = false;
        }
    }
    if (act->open_bulk_eps) {
        deferred_ep1_rx = false;
        if (bulk_eps_open) {
            (void)HAL_PCD_EP_Close(pcd, 0x81U);
            (void)HAL_PCD_EP_Close(pcd, 0x01U);
        }
        (void)HAL_PCD_EP_Flush(pcd, 0x81U);
        (void)HAL_PCD_EP_Open(pcd, 0x81U, USB_MSC_BULK_MPS, EP_TYPE_BULK);
        (void)HAL_PCD_EP_Open(pcd, 0x01U, USB_MSC_BULK_MPS, EP_TYPE_BULK);
        bulk_eps_open = true;
    }
    if (act->set_address) {
        (void)HAL_PCD_SetAddress(pcd, act->address);
    }
    if (act->ep0_arm_setup) {
        (void)USB_EP0_OutStart(pcd->Instance, 0U, (const uint8_t *)pcd->Setup);
    }
    if (act->ep0_stall) {
        (void)HAL_PCD_EP_SetStall(pcd, 0x80U);
        (void)HAL_PCD_EP_SetStall(pcd, 0x00U);
    }
    if (act->ep0_tx) {
        (void)HAL_PCD_EP_Transmit(pcd, 0x00U,
                                  (uint8_t *)(uintptr_t)act->ep0_tx_buf,
                                  act->ep0_tx_len);
    }
    if (act->ep0_rx_status) {
        (void)HAL_PCD_EP_Receive(pcd, 0x00U, NULL, 0U);
    }
    if (act->clear_stall_bulk_in && bulk_eps_open) {
        (void)HAL_PCD_EP_ClrStall(pcd, 0x81U);
    }
    if (act->clear_stall_bulk_out && bulk_eps_open) {
        (void)HAL_PCD_EP_ClrStall(pcd, 0x01U);
    }
    if (act->stall_bulk_in && bulk_eps_open) {
        (void)HAL_PCD_EP_SetStall(pcd, 0x81U);
    }
    if (act->stall_bulk_out && bulk_eps_open) {
        deferred_ep1_rx = false;
        (void)HAL_PCD_EP_SetStall(pcd, 0x01U);
    }
    if (act->bulk_in_tx && bulk_eps_open) {
        (void)HAL_PCD_EP_Transmit(pcd, 0x81U,
                                  (uint8_t *)(uintptr_t)act->bulk_in_buf,
                                  act->bulk_in_len);
    }
    if (act->bulk_out_rx && bulk_eps_open) {
        if (io_in_flight && bot.reset_epoch != io_claimed_epoch) {
            deferred_ep1_rx = true;
        } else {
            deferred_ep1_rx = false;
            (void)HAL_PCD_EP_Receive(pcd, 0x01U, bulk_rx_pkt, USB_MSC_BULK_MPS);
        }
    }
}

void HAL_PCD_MspInit(PCD_HandleTypeDef *pcd)
{
    RCC_PeriphCLKInitTypeDef clk48 = {0};
    GPIO_InitTypeDef gpio = {0};

    if (pcd == NULL || pcd->Instance != USB_OTG_FS) {
        msp_init_ok = false;
        return;
    }

    clk48.PeriphClockSelection = RCC_PERIPHCLK_CLK48;
    clk48.Clk48ClockSelection = RCC_CLK48SOURCE_PLL;
    if (HAL_RCCEx_PeriphCLKConfig(&clk48) != HAL_OK) {
        msp_init_ok = false;
        return;
    }

    /* Configure ONLY PA11 (DM) and PA12 (DP); leave PA9 (USART1_TX VCP) untouched! */
    __HAL_RCC_GPIOA_CLK_ENABLE();
    gpio.Pin = GPIO_PIN_11 | GPIO_PIN_12;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF10_OTG_FS;
    HAL_GPIO_Init(GPIOA, &gpio);

    __HAL_RCC_USB_OTG_FS_CLK_ENABLE();
    msp_init_ok = true;
}

void HAL_PCD_MspDeInit(PCD_HandleTypeDef *pcd)
{
    if (pcd != NULL && pcd->Instance == USB_OTG_FS) {
        __HAL_RCC_USB_OTG_FS_CLK_DISABLE();
    }
}

void HAL_PCD_ResetCallback(PCD_HandleTypeDef *pcd)
{
    UsbBotAction act;

    if (!device_active || pcd != &hpcd) {
        return;
    }
    usb_bot_on_bus_reset(&bot, &act);
    apply_bot_action(pcd, &act);
    (void)HAL_PCD_EP_Open(pcd, 0x00U, USB_MSC_EP0_MPS, EP_TYPE_CTRL);
    (void)HAL_PCD_EP_Open(pcd, 0x80U, USB_MSC_EP0_MPS, EP_TYPE_CTRL);
}

void HAL_PCD_SetupStageCallback(PCD_HandleTypeDef *pcd)
{
    UsbBotAction act;

    if (!device_active || pcd != &hpcd) {
        return;
    }
    usb_bot_on_setup(&bot, (const uint8_t *)pcd->Setup, &act);
    apply_bot_action(pcd, &act);
    notify_pending_io();
}

void HAL_PCD_DataInStageCallback(PCD_HandleTypeDef *pcd, uint8_t epnum)
{
    UsbBotAction act;

    if (!device_active || pcd != &hpcd) {
        return;
    }
    usb_bot_on_ep_in_sent(&bot, epnum, &act);
    apply_bot_action(pcd, &act);
    notify_pending_io();
}

void HAL_PCD_DataOutStageCallback(PCD_HandleTypeDef *pcd, uint8_t epnum)
{
    UsbBotAction act;
    uint32_t rx_len;
    const uint8_t *rx_ptr = NULL;

    if (!device_active || pcd != &hpcd) {
        return;
    }
    rx_len = HAL_PCD_EP_GetRxCount(pcd, epnum);
    if ((epnum & 0x0FU) == 1U) {
        if (rx_len > sizeof(bulk_rx_pkt)) {
            rx_len = sizeof(bulk_rx_pkt);
        }
        rx_ptr = bulk_rx_pkt;
    }
    usb_bot_on_ep_out_received(&bot, epnum, rx_ptr, rx_len, &act);
    apply_bot_action(pcd, &act);
    notify_pending_io();
}

void HAL_PCD_DisconnectCallback(PCD_HandleTypeDef *pcd)
{
    if (device_active && pcd == &hpcd) {
        bot.configured = false;
        bot.reset_epoch++;
        bot.disk_op = USB_BOT_DISK_NONE;
        deferred_ep1_rx = false;
    }
}

bool usb_msc_device_start(uint32_t block_count, bool media_present,
                          UsbMscNotify notify, void *context)
{
    uint32_t mask;

    if (device_active) {
        usb_msc_device_stop();
    }

    mask = __get_PRIMASK();
    __disable_irq();
    usb_bot_init(&bot, block_count, media_present);
    notify_cb = notify;
    notify_ctx = context;
    io_in_flight = false;
    io_claimed_epoch = 0U;
    deferred_ep1_rx = false;
    bulk_eps_open = false;
    msp_init_ok = false;
    __set_PRIMASK(mask);

    memset(&hpcd, 0, sizeof(hpcd));
    hpcd.Instance = USB_OTG_FS;
    hpcd.Init.dev_endpoints = 4U;
    hpcd.Init.speed = PCD_SPEED_FULL;
    hpcd.Init.dma_enable = DISABLE;
    hpcd.Init.phy_itface = PCD_PHY_EMBEDDED;
    hpcd.Init.Sof_enable = DISABLE;
    hpcd.Init.low_power_enable = DISABLE;
    hpcd.Init.lpm_enable = DISABLE;
    hpcd.Init.vbus_sensing_enable = DISABLE;
    hpcd.Init.use_dedicated_ep1 = DISABLE;

    if (HAL_PCD_Init(&hpcd) != HAL_OK || !msp_init_ok) {
        __HAL_RCC_USB_OTG_FS_CLK_DISABLE();
        return false;
    }

    (void)HAL_PCDEx_SetRxFiFo(&hpcd, USB_FIFO_RX_WORDS);
    (void)HAL_PCDEx_SetTxFiFo(&hpcd, 0U, USB_FIFO_TX0_WORDS);
    (void)HAL_PCDEx_SetTxFiFo(&hpcd, 1U, USB_FIFO_TX1_WORDS);

    device_active = true;
    HAL_NVIC_SetPriority(OTG_FS_IRQn, USB_OTG_FS_IRQ_PRIORITY, 0U);
    HAL_NVIC_ClearPendingIRQ(OTG_FS_IRQn);
    HAL_NVIC_EnableIRQ(OTG_FS_IRQn);

    if (HAL_PCD_Start(&hpcd) != HAL_OK) {
        mask = __get_PRIMASK();
        __disable_irq();
        device_active = false;
        HAL_NVIC_DisableIRQ(OTG_FS_IRQn);
        HAL_NVIC_ClearPendingIRQ(OTG_FS_IRQn);
        __DSB();
        __ISB();
        __set_PRIMASK(mask);
        (void)HAL_PCD_DeInit(&hpcd);
        return false;
    }
    return true;
}

void usb_msc_device_stop(void)
{
    uint32_t mask;

    if (!device_active) {
        return;
    }

    mask = __get_PRIMASK();
    __disable_irq();
    device_active = false;
    io_in_flight = false;
    io_claimed_epoch = 0U;
    deferred_ep1_rx = false;
    bulk_eps_open = false;
    bot.configured = false;
    bot.disk_op = USB_BOT_DISK_NONE;
    notify_cb = NULL;
    notify_ctx = NULL;
    HAL_NVIC_DisableIRQ(OTG_FS_IRQn);
    HAL_NVIC_ClearPendingIRQ(OTG_FS_IRQn);
    __DSB();
    __ISB();
    __set_PRIMASK(mask);

    (void)HAL_PCD_Stop(&hpcd);
    HAL_NVIC_ClearPendingIRQ(OTG_FS_IRQn);
    (void)HAL_PCD_DeInit(&hpcd);
    __HAL_RCC_USB_OTG_FS_CLK_DISABLE();
}

bool usb_msc_device_pending_io(UsbBotDiskOp *op, uint32_t *lba,
                               uint32_t *sectors, uint8_t **buffer)
{
    uint32_t mask = __get_PRIMASK();
    bool pending = false;

    __disable_irq();
    if (device_active && !io_in_flight &&
        usb_bot_pending_disk_op(&bot, op, lba, sectors, buffer)) {
        io_in_flight = true;
        io_claimed_epoch = bot.reset_epoch;
        pending = true;
    }
    __set_PRIMASK(mask);
    return pending;
}

void usb_msc_device_complete_io(bool ok)
{
    uint32_t mask = __get_PRIMASK();

    __disable_irq();
    if (!device_active || !io_in_flight) {
        io_in_flight = false;
        __set_PRIMASK(mask);
        return;
    }
    io_in_flight = false;
    if (io_claimed_epoch == bot.reset_epoch) {
        UsbBotAction act;
        usb_bot_complete_disk_op(&bot, ok, &act);
        apply_bot_action(&hpcd, &act);
    } else if (deferred_ep1_rx && bot.configured && bulk_eps_open &&
               !bot.ep_out_stalled && !bot.wedged) {
        deferred_ep1_rx = false;
        (void)HAL_PCD_EP_Receive(&hpcd, 0x01U, bulk_rx_pkt, USB_MSC_BULK_MPS);
    } else {
        deferred_ep1_rx = false;
        bot.bulk_out_armed = false;
    }
    __set_PRIMASK(mask);
}

void usb_msc_device_get_status(UsbMscStatus *status)
{
    uint32_t mask;

    if (status == NULL) {
        return;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    status->active = device_active;
    status->configured = device_active && bot.configured;
    status->ejected = bot.ejected;
    status->media_present = bot.media_present;
    status->block_count = bot.block_count;
    status->read_sectors = bot.read_sectors;
    status->write_sectors = bot.write_sectors;
    status->io_errors = bot.io_errors;
    __set_PRIMASK(mask);
}

void usb_msc_device_irq(void)
{
    if (device_active) {
        HAL_PCD_IRQHandler(&hpcd);
    } else {
        HAL_NVIC_DisableIRQ(OTG_FS_IRQn);
    }
}
