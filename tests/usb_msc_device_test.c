#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "usb_msc_device.h"
#include "stm32f7xx_hal.h"

TestCoreControl test_core;
USB_OTG_GlobalTypeDef test_usb_otg_fs;
GPIO_TypeDef test_uart_gpio[2];
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static PCD_HandleTypeDef *active_pcd;
static uint32_t gpioa_clk_enables;
static uint32_t otg_clk_enables;
static uint32_t otg_clk_disables;
static uint32_t clk48_configs;
static uint32_t gpio_init_calls;
static uint32_t gpioa_configured_pins;
static uint16_t rx_fifo_words;
static uint16_t tx_fifo_words[4];
static uint32_t pcd_starts;
static uint32_t pcd_stops;
static uint32_t pcd_deinits;
static uint32_t pcd_irq_calls;
static bool nvic_otg_enabled;
static uint32_t nvic_otg_priority;
static uint32_t nvic_disable_calls;
static uint32_t last_nvic_disable_primask;
static bool pcd_stop_saw_nvic_disabled;
static uint8_t latched_address;
static bool address_set_before_status_in;
static uint32_t seq_counter;
static uint32_t set_addr_seq;
static uint32_t ep0_status_in_seq;
static bool ep0_status_out_armed;

static bool ep_opened_in[4];
static bool ep_opened_out[4];
static uint16_t ep_mps_in[4];
static uint16_t ep_mps_out[4];
static uint8_t ep_type_in[4];
static uint8_t ep_type_out[4];

static uint8_t *ep_rx_buf[4];
static uint32_t ep_rx_len[4];
static uint32_t ep_rx_actual[4];
static bool ep_rx_armed[4];

static const uint8_t *ep_tx_buf[4];
static uint32_t ep_tx_len[4];
static bool ep_tx_armed[4];

static bool ep_stalled_in[4];
static bool ep_stalled_out[4];
static uint32_t ep_clr_stall_in[4];
static uint32_t ep_clr_stall_out[4];

static uint32_t notify_calls;
static void *last_notify_ctx;

typedef enum {
    SIM_IRQ_NONE = 0,
    SIM_IRQ_RESET,
    SIM_IRQ_SETUP,
    SIM_IRQ_DATA_IN,
    SIM_IRQ_DATA_OUT
} SimIrqEvent;

static SimIrqEvent sim_irq_event;
static uint8_t sim_irq_epnum;

void test_usb_gpioa_clk_enable(void)
{
    gpioa_clk_enables++;
}

void test_usb_otg_fs_clk_enable(void)
{
    otg_clk_enables++;
}

void test_usb_otg_fs_clk_disable(void)
{
    otg_clk_disables++;
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clk)
{
    assert(clk != NULL);
    assert(clk->PeriphClockSelection == RCC_PERIPHCLK_CLK48);
    assert(clk->Clk48ClockSelection == RCC_CLK48SOURCE_PLL);
    clk48_configs++;
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *gpio)
{
    assert(port == GPIOA && gpio != NULL);
    /* PA9 (USART1_TX ST-LINK VCP) and PA10 MUST NEVER be touched by USB! */
    assert((gpio->Pin & (GPIO_PIN_9 | GPIO_PIN_10)) == 0U);
    assert(gpio->Pin == (GPIO_PIN_11 | GPIO_PIN_12));
    assert(gpio->Mode == GPIO_MODE_AF_PP);
    assert(gpio->Pull == GPIO_NOPULL);
    assert(gpio->Speed == GPIO_SPEED_FREQ_VERY_HIGH);
    assert(gpio->Alternate == GPIO_AF10_OTG_FS);
    gpio_init_calls++;
    gpioa_configured_pins |= gpio->Pin;
}

void HAL_NVIC_SetPriority(IRQn_Type irqn, uint32_t preempt, uint32_t sub)
{
    assert(irqn == OTG_FS_IRQn);
    assert(sub == 0U);
    nvic_otg_priority = preempt;
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irqn)
{
    assert(irqn == OTG_FS_IRQn);
}

void HAL_NVIC_EnableIRQ(IRQn_Type irqn)
{
    assert(irqn == OTG_FS_IRQn);
    nvic_otg_enabled = true;
}

void HAL_NVIC_DisableIRQ(IRQn_Type irqn)
{
    assert(irqn == OTG_FS_IRQn);
    nvic_otg_enabled = false;
    nvic_disable_calls++;
    last_nvic_disable_primask = test_primask;
}

HAL_StatusTypeDef HAL_PCD_Init(PCD_HandleTypeDef *hpcd)
{
    assert(hpcd != NULL && hpcd->Instance == USB_OTG_FS);
    active_pcd = hpcd;
    HAL_PCD_MspInit(hpcd);
    hpcd->State = HAL_PCD_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_DeInit(PCD_HandleTypeDef *hpcd)
{
    assert(hpcd == active_pcd);
    HAL_PCD_MspDeInit(hpcd);
    hpcd->State = HAL_PCD_STATE_RESET;
    pcd_deinits++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCDEx_SetRxFiFo(PCD_HandleTypeDef *hpcd, uint16_t size)
{
    assert(hpcd == active_pcd);
    rx_fifo_words = size;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCDEx_SetTxFiFo(PCD_HandleTypeDef *hpcd, uint8_t fifo, uint16_t size)
{
    assert(hpcd == active_pcd && fifo < 4U);
    tx_fifo_words[fifo] = size;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_Start(PCD_HandleTypeDef *hpcd)
{
    assert(hpcd == active_pcd);
    pcd_starts++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_Stop(PCD_HandleTypeDef *hpcd)
{
    assert(hpcd == active_pcd);
    pcd_stop_saw_nvic_disabled = !nvic_otg_enabled && (test_primask == 0U);
    pcd_stops++;
    return HAL_OK;
}

HAL_StatusTypeDef USB_EP0_OutStart(const USB_OTG_GlobalTypeDef *usbx,
                                   uint8_t dma, const uint8_t *psetup)
{
    assert(usbx == USB_OTG_FS && dma == 0U && psetup != NULL);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_SetAddress(PCD_HandleTypeDef *hpcd, uint8_t address)
{
    assert(hpcd == active_pcd);
    latched_address = address;
    set_addr_seq = ++seq_counter;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_Open(PCD_HandleTypeDef *hpcd, uint8_t ep_addr,
                                  uint16_t ep_mps, uint8_t ep_type)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    if ((ep_addr & 0x80U) != 0U) {
        ep_opened_in[idx] = true;
        ep_mps_in[idx] = ep_mps;
        ep_type_in[idx] = ep_type;
    } else {
        ep_opened_out[idx] = true;
        ep_mps_out[idx] = ep_mps;
        ep_type_out[idx] = ep_type;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_Close(PCD_HandleTypeDef *hpcd, uint8_t ep_addr)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    if ((ep_addr & 0x80U) != 0U) {
        ep_opened_in[idx] = false;
        ep_tx_armed[idx] = false;
        ep_stalled_in[idx] = false;
    } else {
        ep_opened_out[idx] = false;
        ep_rx_armed[idx] = false;
        ep_stalled_out[idx] = false;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_Flush(PCD_HandleTypeDef *hpcd, uint8_t ep_addr)
{
    assert(hpcd == active_pcd);
    (void)ep_addr;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_Receive(PCD_HandleTypeDef *hpcd, uint8_t ep_addr,
                                     uint8_t *buf, uint32_t len)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && (ep_addr & 0x80U) == 0U && idx < 4U);
    if (idx == 1U) {
        /* Bulk OUT on Synopsys FS MUST be armed with a multiple of 64 B (never 31 B)! */
        assert(buf != NULL && len >= USB_MSC_BULK_MPS && (len % USB_MSC_BULK_MPS) == 0U);
    }
    if (idx == 0U && len == 0U) {
        ep0_status_out_armed = true;
    }
    ep_rx_buf[idx] = buf;
    ep_rx_len[idx] = len;
    ep_rx_armed[idx] = true;
    return HAL_OK;
}

uint32_t HAL_PCD_EP_GetRxCount(PCD_HandleTypeDef const *hpcd, uint8_t ep_addr)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    return ep_rx_actual[idx];
}

HAL_StatusTypeDef HAL_PCD_EP_Transmit(PCD_HandleTypeDef *hpcd, uint8_t ep_addr,
                                      uint8_t *buf, uint32_t len)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    if (idx == 0U && len == 0U) {
        ep0_status_in_seq = ++seq_counter;
        if (set_addr_seq != 0U && set_addr_seq < ep0_status_in_seq) {
            address_set_before_status_in = true;
        }
    }
    ep_tx_buf[idx] = buf;
    ep_tx_len[idx] = len;
    ep_tx_armed[idx] = true;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_SetStall(PCD_HandleTypeDef *hpcd, uint8_t ep_addr)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    if ((ep_addr & 0x80U) != 0U) {
        ep_stalled_in[idx] = true;
    } else {
        ep_stalled_out[idx] = true;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_PCD_EP_ClrStall(PCD_HandleTypeDef *hpcd, uint8_t ep_addr)
{
    uint8_t idx = ep_addr & 0x0FU;
    assert(hpcd == active_pcd && idx < 4U);
    if ((ep_addr & 0x80U) != 0U) {
        ep_stalled_in[idx] = false;
        ep_clr_stall_in[idx]++;
    } else {
        ep_stalled_out[idx] = false;
        ep_clr_stall_out[idx]++;
    }
    return HAL_OK;
}

void HAL_PCD_IRQHandler(PCD_HandleTypeDef *hpcd)
{
    assert(hpcd == active_pcd);
    pcd_irq_calls++;
    switch (sim_irq_event) {
    case SIM_IRQ_RESET:
        HAL_PCD_ResetCallback(hpcd);
        break;
    case SIM_IRQ_SETUP:
        HAL_PCD_SetupStageCallback(hpcd);
        break;
    case SIM_IRQ_DATA_IN:
        HAL_PCD_DataInStageCallback(hpcd, sim_irq_epnum);
        break;
    case SIM_IRQ_DATA_OUT:
        HAL_PCD_DataOutStageCallback(hpcd, sim_irq_epnum);
        break;
    case SIM_IRQ_NONE:
    default:
        break;
    }
}

static void on_usb_notify(void *context)
{
    notify_calls++;
    last_notify_ctx = context;
}

static void fire_setup(const uint8_t setup[8])
{
    memcpy(active_pcd->Setup, setup, 8U);
    sim_irq_event = SIM_IRQ_SETUP;
    usb_msc_device_irq();
    sim_irq_event = SIM_IRQ_NONE;
}

static void fire_ep_in(uint8_t epnum)
{
    assert(ep_tx_armed[epnum]);
    ep_tx_armed[epnum] = false;
    sim_irq_event = SIM_IRQ_DATA_IN;
    sim_irq_epnum = epnum;
    usb_msc_device_irq();
    sim_irq_event = SIM_IRQ_NONE;
}

static void fire_ep_out(uint8_t epnum, const uint8_t *payload, uint32_t len)
{
    assert(ep_rx_armed[epnum]);
    ep_rx_armed[epnum] = false;
    if (len > 0U) {
        assert(ep_rx_buf[epnum] != NULL && len <= ep_rx_len[epnum]);
        memcpy(ep_rx_buf[epnum], payload, len);
    }
    ep_rx_actual[epnum] = len;
    sim_irq_event = SIM_IRQ_DATA_OUT;
    sim_irq_epnum = epnum;
    usb_msc_device_irq();
    sim_irq_event = SIM_IRQ_NONE;
}

int main(void)
{
    uint32_t cookie = 0xCAFE1234UL;
    UsbMscStatus status = {0};
    UsbBotDiskOp op = USB_BOT_DISK_NONE;
    uint32_t lba = 0U;
    uint32_t sectors = 0U;
    uint8_t *io_buf = NULL;
    uint32_t i;

    /* 1. Start USB MSC Device: verify PA11|PA12-only GPIO, VBUS disabled, FIFOs = 0x140, IRQ prio 6 */
    assert(usb_msc_device_start(2048U, true, on_usb_notify, &cookie));
    assert(active_pcd != NULL);
    assert(clk48_configs == 1U);
    assert(gpioa_clk_enables == 1U && otg_clk_enables == 1U && otg_clk_disables == 0U);
    assert(gpio_init_calls == 1U && gpioa_configured_pins == (GPIO_PIN_11 | GPIO_PIN_12));
    assert(active_pcd->Init.dev_endpoints == 4U);
    assert(active_pcd->Init.speed == PCD_SPEED_FULL);
    assert(active_pcd->Init.dma_enable == DISABLE);
    assert(active_pcd->Init.phy_itface == PCD_PHY_EMBEDDED);
    assert(active_pcd->Init.Sof_enable == DISABLE);
    assert(active_pcd->Init.low_power_enable == DISABLE);
    assert(active_pcd->Init.lpm_enable == DISABLE);
    assert(active_pcd->Init.vbus_sensing_enable == DISABLE);
    assert(active_pcd->Init.use_dedicated_ep1 == DISABLE);
    assert(rx_fifo_words == 0x80U);
    assert(tx_fifo_words[0] == 0x40U && tx_fifo_words[1] == 0x80U);
    assert((uint32_t)rx_fifo_words + tx_fifo_words[0] + tx_fifo_words[1] == 0x140U);
    assert(nvic_otg_enabled && nvic_otg_priority == 6U && pcd_starts == 1U);

    /* 2. Bus Reset -> opens EP0 OUT & IN (64 B CTRL) */
    sim_irq_event = SIM_IRQ_RESET;
    usb_msc_device_irq();
    sim_irq_event = SIM_IRQ_NONE;
    assert(ep_opened_out[0] && ep_mps_out[0] == 64U && ep_type_out[0] == EP_TYPE_CTRL);
    assert(ep_opened_in[0] && ep_mps_in[0] == 64U && ep_type_in[0] == EP_TYPE_CTRL);

    /* 3. SET_ADDRESS(3): HAL_PCD_SetAddress MUST run before Status-IN ZLP */
    {
        const uint8_t set_addr[8] = {0x00U, 0x05U, 3U, 0U, 0U, 0U, 0U, 0U};
        fire_setup(set_addr);
        assert(latched_address == 3U && address_set_before_status_in);
        fire_ep_in(0U);
    }

    /* 4. GET_DESCRIPTOR(DEVICE): Data-IN followed by Status-OUT ZLP arming */
    {
        const uint8_t get_dev[8] = {0x80U, 0x06U, 0x00U, 0x01U, 0U, 0U, 64U, 0U};
        ep0_status_out_armed = false;
        fire_setup(get_dev);
        assert(ep_tx_armed[0] && ep_tx_len[0] == 18U);
        fire_ep_in(0U);
        assert(ep0_status_out_armed);
        fire_ep_out(0U, NULL, 0U);
    }

    /* 5. SET_CONFIGURATION(1): opens Bulk IN 0x81 & OUT 0x01 (64 B) and arms 64 B CBW RX */
    {
        const uint8_t set_cfg[8] = {0x00U, 0x09U, 1U, 0U, 0U, 0U, 0U, 0U};
        fire_setup(set_cfg);
        fire_ep_in(0U);
        assert(ep_opened_in[1] && ep_mps_in[1] == 64U && ep_type_in[1] == EP_TYPE_BULK);
        assert(ep_opened_out[1] && ep_mps_out[1] == 64U && ep_type_out[1] == EP_TYPE_BULK);
        assert(ep_rx_armed[1] && ep_rx_len[1] == 64U);
    }

    /* 6. READ_10 (2 sectors at LBA 10) stages disk op and invokes notify callback */
    {
        uint8_t cbw[31] = {
            'U', 'S', 'B', 'C',
            0x01U, 0x02U, 0x03U, 0x04U,
            0x00U, 0x04U, 0x00U, 0x00U, /* 1024 bytes */
            0x80U, 0x00U, 10U,
            0x28U, 0x00U, 0x00U, 0x00U, 0x00U, 10U, 0x00U, 0x00U, 2U, 0x00U
        };
        assert(notify_calls == 0U);
        fire_ep_out(1U, cbw, sizeof(cbw));
        assert(notify_calls == 1U && last_notify_ctx == &cookie);

        test_primask = 0U;
        assert(usb_msc_device_pending_io(&op, &lba, &sectors, &io_buf));
        assert(test_primask == 0U);
        assert(op == USB_BOT_DISK_READ && lba == 10U && sectors == 2U && io_buf != NULL);

        for (i = 0U; i < 1024U; ++i) {
            io_buf[i] = (uint8_t)(i & 0xFFU);
        }
        usb_msc_device_complete_io(true);
        assert(test_primask == 0U);

        for (i = 0U; i < 1024U / 64U; ++i) {
            assert(ep_tx_armed[1] && ep_tx_len[1] == 64U);
            fire_ep_in(1U);
        }
        assert(ep_tx_armed[1] && ep_tx_len[1] == 13U);
        assert(memcmp(ep_tx_buf[1], "USBS", 4U) == 0 && ep_tx_buf[1][12] == 0U);
        fire_ep_in(1U);
        assert(ep_rx_armed[1]);
    }

    /* 7. WRITE_10 (1 sector at LBA 20) notifies only once full chunk arrives */
    {
        uint8_t cbw[31] = {
            'U', 'S', 'B', 'C',
            0x05U, 0x06U, 0x07U, 0x08U,
            0x00U, 0x02U, 0x00U, 0x00U, /* 512 bytes */
            0x00U, 0x00U, 10U,
            0x2AU, 0x00U, 0x00U, 0x00U, 0x00U, 20U, 0x00U, 0x00U, 1U, 0x00U
        };
        uint8_t pkt[64];

        fire_ep_out(1U, cbw, sizeof(cbw));
        assert(notify_calls == 1U);
        for (i = 0U; i < 8U; ++i) {
            memset(pkt, (int)(0x30U + i), sizeof(pkt));
            fire_ep_out(1U, pkt, sizeof(pkt));
            if (i < 7U) {
                assert(notify_calls == 1U && ep_rx_armed[1]);
            }
        }
        assert(notify_calls == 2U && !ep_rx_armed[1]);
        assert(usb_msc_device_pending_io(&op, &lba, &sectors, &io_buf));
        assert(op == USB_BOT_DISK_WRITE && lba == 20U && sectors == 1U && io_buf != NULL);
        assert(io_buf[0] == 0x30U && io_buf[511] == 0x37U);

        usb_msc_device_complete_io(true);
        assert(ep_tx_armed[1] && ep_tx_len[1] == 13U && ep_tx_buf[1][12] == 0U);
        fire_ep_in(1U);
        assert(ep_rx_armed[1]);
    }

    usb_msc_device_get_status(&status);
    assert(status.active && status.configured && !status.ejected && status.media_present);
    assert(status.block_count == 2048U);
    assert(status.read_sectors == 2U && status.write_sectors == 1U && status.io_errors == 0U);

    /* 8. BOT Phase Error wedges endpoints across CLEAR_FEATURE(HALT) until BOT Reset */
    {
        uint8_t bad_cbw[31] = {
            'U', 'S', 'B', 'C',
            0x09U, 0x0AU, 0x0BU, 0x0CU,
            0x00U, 0x00U, 0x00U, 0x00U, /* 0 bytes vs 1-sector READ_10 -> Phase Error */
            0x80U, 0x00U, 10U,
            0x28U, 0x00U, 0x00U, 0x00U, 0x00U, 0U, 0x00U, 0x00U, 1U, 0x00U
        };
        const uint8_t clr_in[8]  = {0x02U, 0x01U, 0U, 0U, 0x81U, 0U, 0U, 0U};
        const uint8_t clr_out[8] = {0x02U, 0x01U, 0U, 0U, 0x01U, 0U, 0U, 0U};
        const uint8_t bot_rst[8] = {0x21U, 0xFFU, 0U, 0U, 0x00U, 0U, 0U, 0U};
        uint32_t clr_in_before = ep_clr_stall_in[1];
        uint32_t clr_out_before = ep_clr_stall_out[1];

        fire_ep_out(1U, bad_cbw, sizeof(bad_cbw));
        assert(ep_tx_armed[1] && ep_tx_len[1] == 13U && ep_tx_buf[1][12] == 2U);
        fire_ep_in(1U);
        assert(ep_stalled_in[1] && ep_stalled_out[1] && !ep_rx_armed[1]);

        fire_setup(clr_in);
        fire_ep_in(0U);
        fire_setup(clr_out);
        fire_ep_in(0U);
        assert(ep_clr_stall_in[1] == clr_in_before && ep_clr_stall_out[1] == clr_out_before);
        assert(ep_stalled_in[1] && ep_stalled_out[1] && !ep_rx_armed[1]);

        fire_setup(bot_rst);
        fire_ep_in(0U);
        assert(!ep_stalled_in[1] && !ep_stalled_out[1] && ep_rx_armed[1]);
    }

    /* 9. Mid-transfer USB Bus Reset + SET_CONFIGURATION(1) & BOT_MASS_STORAGE_RESET
     *    while SDMMC I/O is in flight: holds off EP 0x01 RX, keeps EP0 off data_buf,
     *    ignores stale usb_msc_device_complete_io(), then arms EP 0x01 RX cleanly. */
    {
        uint8_t read_cbw[31] = {
            'U', 'S', 'B', 'C',
            0x11U, 0x22U, 0x33U, 0x44U,
            0x00U, 0x04U, 0x00U, 0x00U, /* 1024 bytes */
            0x80U, 0x00U, 10U,
            0x28U, 0x00U, 0x00U, 0x00U, 0x00U, 40U, 0x00U, 0x00U, 2U, 0x00U
        };
        uint8_t write_cbw[31] = {
            'U', 'S', 'B', 'C',
            0x55U, 0x66U, 0x77U, 0x88U,
            0x00U, 0x02U, 0x00U, 0x00U, /* 512 bytes */
            0x00U, 0x00U, 10U,
            0x2AU, 0x00U, 0x00U, 0x00U, 0x00U, 50U, 0x00U, 0x00U, 1U, 0x00U
        };
        uint8_t tur_cbw[31] = {
            'U', 'S', 'B', 'C',
            0x99U, 0xAAU, 0xBBU, 0xCCU,
            0x00U, 0x00U, 0x00U, 0x00U,
            0x00U, 0x00U, 6U,
            0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
        };
        const uint8_t set_addr4[8]  = {0x00U, 0x05U, 4U, 0U, 0U, 0U, 0U, 0U};
        const uint8_t get_dev[8]    = {0x80U, 0x06U, 0x00U, 0x01U, 0U, 0U, 64U, 0U};
        const uint8_t get_cfg[8]    = {0x80U, 0x06U, 0x00U, 0x02U, 0U, 0U, 64U, 0U};
        const uint8_t get_str3[8]   = {0x80U, 0x06U, 0x03U, 0x03U, 0x09U, 0x04U, 64U, 0U};
        const uint8_t set_cfg1[8]   = {0x00U, 0x09U, 1U, 0U, 0U, 0U, 0U, 0U};
        const uint8_t get_maxlun[8] = {0xA1U, 0xFEU, 0U, 0U, 0U, 0U, 1U, 0U};
        const uint8_t bot_rst[8]    = {0x21U, 0xFFU, 0U, 0U, 0x00U, 0U, 0U, 0U};
        uint8_t pkt[64];
        uintptr_t buf_start;
        uintptr_t buf_end;
        uint32_t prev_notify = notify_calls;

        /* Claim in-flight READ_10 */
        fire_ep_out(1U, read_cbw, sizeof(read_cbw));
        assert(notify_calls == prev_notify + 1U);
        assert(usb_msc_device_pending_io(&op, &lba, &sectors, &io_buf));
        assert(op == USB_BOT_DISK_READ && lba == 40U && sectors == 2U && io_buf != NULL);
        assert(!usb_msc_device_pending_io(&op, &lba, &sectors, &io_buf));

        buf_start = (uintptr_t)io_buf;
        buf_end = buf_start + USB_MSC_BUF_BYTES;
        for (i = 0U; i < USB_MSC_BUF_BYTES; ++i) {
            io_buf[i] = (uint8_t)((i * 13U + 0x5AU) & 0xFFU);
        }

        /* Mid-transfer USB Bus Reset + re-enumeration while io_in_flight is true */
        sim_irq_event = SIM_IRQ_RESET;
        usb_msc_device_irq();
        sim_irq_event = SIM_IRQ_NONE;
        assert(!ep_opened_in[1] && !ep_opened_out[1] && !ep_rx_armed[1]);

        fire_setup(set_addr4);
        fire_ep_in(0U);

        /* EP0 descriptors MUST use ep0_buf, NEVER bot.data_buf */
        fire_setup(get_dev);
        assert(ep_tx_armed[0] && ep_tx_buf[0] != NULL);
        assert((uintptr_t)ep_tx_buf[0] < buf_start || (uintptr_t)ep_tx_buf[0] >= buf_end);
        fire_ep_in(0U);
        fire_ep_out(0U, NULL, 0U);

        fire_setup(get_cfg);
        assert(ep_tx_armed[0] && ep_tx_buf[0] != NULL);
        assert((uintptr_t)ep_tx_buf[0] < buf_start || (uintptr_t)ep_tx_buf[0] >= buf_end);
        fire_ep_in(0U);
        fire_ep_out(0U, NULL, 0U);

        fire_setup(get_str3);
        assert(ep_tx_armed[0] && ep_tx_buf[0] != NULL);
        assert((uintptr_t)ep_tx_buf[0] < buf_start || (uintptr_t)ep_tx_buf[0] >= buf_end);
        fire_ep_in(0U);
        fire_ep_out(0U, NULL, 0U);

        /* SET_CONFIGURATION(1) opens Bulk EPs, MUST hold off EP 0x01 Receive while io_in_flight! */
        fire_setup(set_cfg1);
        fire_ep_in(0U);
        assert(ep_opened_in[1] && ep_opened_out[1]);
        assert(!ep_rx_armed[1]);

        /* GET_MAX_LUN also uses ep0_buf and leaves EP 0x01 held off and data_buf intact */
        fire_setup(get_maxlun);
        assert(ep_tx_armed[0] && ep_tx_buf[0] != NULL && ep_tx_len[0] == 1U);
        assert((uintptr_t)ep_tx_buf[0] < buf_start || (uintptr_t)ep_tx_buf[0] >= buf_end);
        fire_ep_in(0U);
        fire_ep_out(0U, NULL, 0U);
        assert(!ep_rx_armed[1]);

        for (i = 0U; i < USB_MSC_BUF_BYTES; ++i) {
            assert(io_buf[i] == (uint8_t)((i * 13U + 0x5AU) & 0xFFU));
        }

        /* Stale SDMMC READ_10 completion arrives: ignored cleanly, and NOW arms EP 0x01 RX! */
        usb_msc_device_complete_io(true);
        assert(!ep_tx_armed[1]);
        assert(ep_rx_armed[1] && ep_rx_len[1] == USB_MSC_BULK_MPS);
        usb_msc_device_get_status(&status);
        assert(status.read_sectors == 2U && status.write_sectors == 1U && status.io_errors == 0U);

        /* Also verify BOT_MASS_STORAGE_RESET mid-transfer during WRITE_10 */
        fire_ep_out(1U, write_cbw, sizeof(write_cbw));
        for (i = 0U; i < 8U; ++i) {
            memset(pkt, (int)(0x60U + i), sizeof(pkt));
            fire_ep_out(1U, pkt, sizeof(pkt));
        }
        assert(usb_msc_device_pending_io(&op, &lba, &sectors, &io_buf));
        assert(op == USB_BOT_DISK_WRITE && lba == 50U && sectors == 1U);

        fire_setup(bot_rst);
        fire_ep_in(0U);
        assert(!ep_rx_armed[1]);

        usb_msc_device_complete_io(true);
        assert(!ep_tx_armed[1]);
        assert(ep_rx_armed[1] && ep_rx_len[1] == USB_MSC_BULK_MPS);
        /* Spurious complete_io when !io_in_flight is a safe no-op */
        usb_msc_device_complete_io(false);
        assert(!ep_tx_armed[1] && ep_rx_armed[1]);
        usb_msc_device_get_status(&status);
        assert(status.read_sectors == 2U && status.write_sectors == 1U && status.io_errors == 0U);

        /* Post-reset CBW on EP 0x01 executes cleanly */
        fire_ep_out(1U, tur_cbw, sizeof(tur_cbw));
        assert(ep_tx_armed[1] && ep_tx_len[1] == 13U);
        assert(memcmp(ep_tx_buf[1], "USBS", 4U) == 0 && ep_tx_buf[1][12] == 0U);
        fire_ep_in(1U);
        assert(ep_rx_armed[1]);
    }

    /* 10. Stop USB MSC Device: OTG_FS_IRQn disabled BEFORE PRIMASK restored;
     *     stray usb_msc_device_irq() when !device_active disables OTG_FS_IRQn cleanly. */
    {
        uint32_t irq_calls_before;

        test_primask = 0U;
        nvic_disable_calls = 0U;
        last_nvic_disable_primask = 0U;
        pcd_stop_saw_nvic_disabled = false;

        usb_msc_device_stop();
        assert(test_primask == 0U);
        assert(nvic_disable_calls >= 1U && last_nvic_disable_primask == 1U);
        assert(pcd_stop_saw_nvic_disabled);
        assert(pcd_stops == 1U && !nvic_otg_enabled && pcd_deinits == 1U && otg_clk_disables >= 1U);
        usb_msc_device_get_status(&status);
        assert(!status.active && !status.configured);

        /* Simulate stray OTG_FS_IRQn while !device_active */
        nvic_otg_enabled = true;
        irq_calls_before = pcd_irq_calls;
        sim_irq_event = SIM_IRQ_RESET;
        usb_msc_device_irq();
        sim_irq_event = SIM_IRQ_NONE;
        assert(!nvic_otg_enabled);
        assert(pcd_irq_calls == irq_calls_before);
    }

    puts("PASS: usb_msc_device configures PA11/PA12-only OTG_FS PCD and bridges BOT/task I/O");
    return 0;
}
