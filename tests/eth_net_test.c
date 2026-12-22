#include <assert.h>
#include <process.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "eth_net.h"
#include "console.h"
#include "stm32f7xx_hal.h"

#define TEST_PHY_BCR   0x00U
#define TEST_PHY_BSR   0x01U
#define TEST_PHY_ID1   0x02U
#define TEST_PHY_ID2   0x03U
#define TEST_PHY_SCSR  0x1FU

TestCoreControl test_core;
SDMMC_TypeDef test_sdmmc;
DMA_Stream_TypeDef test_dma[2];
GPIO_TypeDef test_gpio[2];
USART_TypeDef test_usart;
GPIO_TypeDef test_uart_gpio[2];
GPIO_TypeDef test_eth_gpiog;
ETH_TypeDef test_eth;
uint8_t test_eth_uid[12];
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static uint32_t clk_gpioa;
static uint32_t clk_gpioc;
static uint32_t clk_gpiog;
static uint32_t clk_eth;
static uint32_t clk_eth_disable;
static uint32_t clk_syscfg;

static uint32_t pins_a;
static uint32_t pins_c;
static uint32_t pins_g;
static uint32_t gpio_calls;

static uint32_t ticks;
static bool fail_hal_init;
static bool fail_filter_set;
static bool fail_mac_set;
static bool fail_start_it;
static bool fail_tx;
static bool fail_tx_timeout_corrupt_tch;
static bool phy_reset_stuck;
static uint32_t mdio_clk_calls;
static uint32_t phy_reads;
static uint32_t phy_writes;
static uint32_t bsr_read_idx;
static uint16_t bsr_seq[4];
static uint32_t bsr_seq_len;
static uint16_t phy_regs[32];
static uint32_t phy_reset_reads;
static uint32_t last_bcr_written;

static ETH_HandleTypeDef *active_eth;
static uint32_t eth_init_calls;
static uint32_t eth_start_calls;
static uint32_t eth_stop_calls;
static uint32_t eth_tx_calls;
static uint32_t eth_read_calls;
static uint32_t eth_irq_calls;
static uint32_t mac_set_calls;
static uint32_t filter_set_calls;
static ETH_MACConfigTypeDef last_mac_conf;
static ETH_MACFilterConfigTypeDef last_filter_conf;

static bool nvic_enabled;
static uint32_t nvic_disable_calls;
static uint32_t nvic_priority;
static uint32_t nvic_subpriority;
static uint32_t nvic_clear_calls;

static uint32_t dcache_clean_calls;
static uint32_t dcache_inv_calls;
static uint32_t dcache_clean_inv_calls;
static uint32_t dcache_clean_before_tx;
static uintptr_t last_clean_addr;
static int32_t last_clean_size;
static uintptr_t last_inv_addr;
static int32_t last_inv_size;

static uint32_t ext_wake_calls;
static uint32_t last_tx_len;
static uint8_t last_tx_frame[1600];
static uint32_t last_tx_attrs;
static uint32_t last_tx_csum;
static uint32_t last_tx_crcpad;

static uint8_t *ring_bufs[ETH_RX_DESC_CNT];
static uint32_t ring_idx;
static uint32_t hw_tx_desc_idx;
static uint32_t hw_rx_desc_idx;
static bool pending_rx_ready;
static uint8_t pending_rx_bytes[1600];
static uint16_t pending_rx_len;
static uint32_t pending_rx_err;
static uint32_t rx_inv_before_copy;
static bool sim_irq_rx_cplt;
static bool sim_irq_fbes;
static bool sim_irq_rbus;
static uint32_t rx_alloc_calls;
static uint32_t rx_alloc_nulls;
static uint32_t rx_link_calls;
static uint32_t active_ring_slots;

void test_eth_gpioa_clk_enable(void) { clk_gpioa++; }
void test_eth_gpioc_clk_enable(void) { clk_gpioc++; }
void test_eth_gpiog_clk_enable(void) { clk_gpiog++; }
void test_eth_clk_enable(void)       { clk_eth++; }
void test_eth_clk_disable(void)      { clk_eth_disable++; }
void test_eth_syscfg_clk_enable(void){ clk_syscfg++; }

void SCB_CleanDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U);
    assert(dsize > 0 && (dsize & 31) == 0);
    dcache_clean_calls++;
    last_clean_addr = (uintptr_t)addr;
    last_clean_size = dsize;
}

void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U);
    assert(dsize > 0 && (dsize & 31) == 0);
    dcache_inv_calls++;
    last_inv_addr = (uintptr_t)addr;
    last_inv_size = dsize;
}

void SCB_CleanInvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U);
    assert(dsize > 0 && (dsize & 31) == 0);
    dcache_clean_inv_calls++;
}

void console_signal_external_rx_from_isr(void)
{
    assert(test_ipsr != 0U);
    ext_wake_calls++;
}

uint32_t HAL_GetTick(void)
{
    ticks += 10U;
    return ticks;
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    assert(irq == ETH_IRQn);
    nvic_priority = priority;
    nvic_subpriority = subpriority;
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq)
{
    assert(irq == ETH_IRQn);
    nvic_clear_calls++;
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    assert(irq == ETH_IRQn);
    nvic_enabled = true;
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    assert(irq == ETH_IRQn);
    nvic_enabled = false;
    nvic_disable_calls++;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *gpio)
{
    assert(port != NULL && gpio != NULL);
    assert(gpio->Mode == GPIO_MODE_AF_PP);
    assert(gpio->Pull == GPIO_NOPULL);
    assert(gpio->Speed == GPIO_SPEED_FREQ_VERY_HIGH);
    assert(gpio->Alternate == GPIO_AF11_ETH);
    gpio_calls++;
    if (port == GPIOA) {
        /* Never disturb PA9 (UART) or PA11/PA12 (USB). */
        assert((gpio->Pin & (GPIO_PIN_9 | GPIO_PIN_11 | GPIO_PIN_12)) == 0U);
        pins_a |= gpio->Pin;
    } else if (port == GPIOC) {
        /* Never disturb PC8..PC13 (SDMMC1). */
        assert((gpio->Pin & (GPIO_PIN_8 | GPIO_PIN_9 | GPIO_PIN_10 |
                             GPIO_PIN_11 | GPIO_PIN_12 | GPIO_PIN_13)) == 0U);
        pins_c |= gpio->Pin;
    } else if (port == GPIOG) {
        /* Never disturb PG12 (LTDC). */
        assert((gpio->Pin & GPIO_PIN_12) == 0U);
        pins_g |= gpio->Pin;
    } else {
        assert(!"Unexpected GPIO port");
    }
}

HAL_StatusTypeDef HAL_ETH_Init(ETH_HandleTypeDef *heth)
{
    uint32_t i;
    assert(heth != NULL && heth->Instance == ETH);
    assert(heth->Init.MediaInterface == HAL_ETH_RMII_MODE);
    assert(heth->Init.MACAddr != NULL);
    assert(heth->Init.TxDesc != NULL && heth->Init.RxDesc != NULL);
    assert(((uintptr_t)heth->Init.TxDesc & 31U) == 0U);
    assert(((uintptr_t)heth->Init.RxDesc & 31U) == 0U);
    assert(heth->Init.RxBuffLen == 1536U);
    eth_init_calls++;
    HAL_ETH_MspInit(heth);
    if (fail_hal_init) {
        heth->ErrorCode = HAL_ETH_ERROR_TIMEOUT;
        heth->gState = HAL_ETH_STATE_ERROR;
        return HAL_ERROR;
    }
    active_eth = heth;
    for (i = 0U; i < ETH_RX_DESC_CNT; ++i) {
        heth->RxDescList.RxDesc[i] = (uint32_t)(uintptr_t)(heth->Init.RxDesc + i);
        heth->Init.RxDesc[i].BackupAddr0 = 0U;
        ring_bufs[i] = NULL;
    }
    heth->RxDescList.RxDescIdx = 0U;
    heth->RxDescList.RxBuildDescIdx = 0U;
    heth->TxDescList.CurTxDesc = 0U;
    ring_idx = 0U;
    hw_tx_desc_idx = 0U;
    hw_rx_desc_idx = 0U;
    active_ring_slots = 0U;
    for (i = 0U; i < ETH_TX_DESC_CNT; ++i) {
        heth->Init.TxDesc[i].DESC0 = ETH_DMATXDESC_TCH;
    }
    heth->ErrorCode = HAL_ETH_ERROR_NONE;
    heth->DMAErrorCode = 0U;
    heth->gState = HAL_ETH_STATE_READY;
    return HAL_OK;
}

void HAL_ETH_SetMDIOClockRange(ETH_HandleTypeDef *heth)
{
    assert(heth == active_eth);
    mdio_clk_calls++;
}

HAL_StatusTypeDef HAL_ETH_ReadPHYRegister(ETH_HandleTypeDef *heth, uint32_t addr,
                                          uint32_t reg, uint32_t *val)
{
    assert(heth == active_eth && addr == 0U && reg < 32U && val != NULL);
    /* MDIO clock divider MUST be configured before touching the PHY! */
    assert(mdio_clk_calls >= 1U);
    phy_reads++;
    if (reg == TEST_PHY_BCR) {
        if ((phy_regs[TEST_PHY_BCR] & 0x8000U) != 0U) {
            phy_reset_reads++;
            if (!phy_reset_stuck && phy_reset_reads >= 2U) {
                phy_regs[TEST_PHY_BCR] &= 0x7FFFU;
            }
        }
        *val = phy_regs[TEST_PHY_BCR];
        return HAL_OK;
    }
    if (reg == TEST_PHY_BSR && bsr_seq_len > 0U) {
        uint32_t idx = bsr_read_idx < bsr_seq_len ? bsr_read_idx : (bsr_seq_len - 1U);
        bsr_read_idx++;
        *val = bsr_seq[idx];
        return HAL_OK;
    }
    *val = phy_regs[reg];
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_WritePHYRegister(const ETH_HandleTypeDef *heth, uint32_t addr,
                                           uint32_t reg, uint32_t val)
{
    assert(heth == active_eth && addr == 0U && reg < 32U);
    assert(mdio_clk_calls >= 1U);
    phy_writes++;
    phy_regs[reg] = (uint16_t)(val & 0xFFFFU);
    if (reg == TEST_PHY_BCR) {
        last_bcr_written = val & 0xFFFFU;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_GetMACConfig(const ETH_HandleTypeDef *heth,
                                       ETH_MACConfigTypeDef *macconf)
{
    assert(heth == active_eth && macconf != NULL);
    *macconf = last_mac_conf;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_SetMACConfig(ETH_HandleTypeDef *heth,
                                       ETH_MACConfigTypeDef *macconf)
{
    assert(heth == active_eth && macconf != NULL);
    if (fail_mac_set) {
        heth->ErrorCode = HAL_ETH_ERROR_MAC;
        return HAL_ERROR;
    }
    last_mac_conf = *macconf;
    mac_set_calls++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_GetMACFilterConfig(const ETH_HandleTypeDef *heth,
                                             ETH_MACFilterConfigTypeDef *cfg)
{
    assert(heth == active_eth && cfg != NULL);
    *cfg = last_filter_conf;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_SetMACFilterConfig(ETH_HandleTypeDef *heth,
                                             const ETH_MACFilterConfigTypeDef *cfg)
{
    assert(heth == active_eth && cfg != NULL);
    if (fail_filter_set) {
        heth->ErrorCode = HAL_ETH_ERROR_MAC;
        return HAL_ERROR;
    }
    last_filter_conf = *cfg;
    filter_set_calls++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_Start_IT(ETH_HandleTypeDef *heth)
{
    uint32_t i;
    assert(heth == active_eth && heth->gState == HAL_ETH_STATE_READY);
    if (fail_start_it) {
        heth->ErrorCode = HAL_ETH_ERROR_DMA;
        return HAL_ERROR;
    }
    eth_start_calls++;
    for (i = 0U; i < ETH_RX_DESC_CNT; ++i) {
        if (ring_bufs[i] == NULL) {
            uint8_t *buf = NULL;
            rx_alloc_calls++;
            HAL_ETH_RxAllocateCallback(&buf);
            if (buf == NULL) {
                rx_alloc_nulls++;
            } else {
                assert(((uintptr_t)buf & 31U) == 0U);
                ring_bufs[i] = buf;
                active_ring_slots++;
            }
        }
    }
    heth->gState = HAL_ETH_STATE_STARTED;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_Stop_IT(ETH_HandleTypeDef *heth)
{
    assert(heth == active_eth && heth->gState == HAL_ETH_STATE_STARTED);
    eth_stop_calls++;
    /* Mirror STM32F7 DMA stop resetting HW ring pointers to DMATDLAR/DMARDLAR while CubeF7 SW indices stay unchanged. */
    hw_tx_desc_idx = 0U;
    hw_rx_desc_idx = 0U;
    heth->gState = HAL_ETH_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_Transmit(ETH_HandleTypeDef *heth,
                                   ETH_TxPacketConfigTypeDef *cfg,
                                   uint32_t timeout)
{
    assert(heth == active_eth && heth->gState == HAL_ETH_STATE_STARTED);
    assert(cfg != NULL && cfg->TxBuffer != NULL && cfg->TxBuffer->buffer != NULL);
    assert(timeout > 0U);
    assert(((uintptr_t)cfg->TxBuffer->buffer & 31U) == 0U);
    assert(cfg->Length == cfg->TxBuffer->len);
    eth_tx_calls++;
    dcache_clean_before_tx = dcache_clean_calls;
    last_tx_attrs = cfg->Attributes;
    last_tx_csum = cfg->ChecksumCtrl;
    last_tx_crcpad = cfg->CRCPadCtrl;
    last_tx_len = cfg->Length;
    memcpy(last_tx_frame, cfg->TxBuffer->buffer, cfg->Length);
    if (heth->TxDescList.CurTxDesc != hw_tx_desc_idx) {
        /* Desynced SW CurTxDesc vs HW DMATDLAR pointer causes a 50 ms TX timeout. */
        heth->ErrorCode |= HAL_ETH_ERROR_TIMEOUT;
        heth->Init.TxDesc[heth->TxDescList.CurTxDesc].DESC0 =
            ETH_DMATXDESC_FS | ETH_DMATXDESC_LS;
        return HAL_ERROR;
    }
    if (fail_tx_timeout_corrupt_tch) {
        /* Mirror CubeF7 stm32f7xx_hal_eth.c:1014-1019 clearing ETH_DMATXDESC_TCH. */
        heth->ErrorCode |= HAL_ETH_ERROR_TIMEOUT;
        heth->Init.TxDesc[0].DESC0 = ETH_DMATXDESC_FS | ETH_DMATXDESC_LS;
        return HAL_ERROR;
    }
    if (fail_tx) {
        heth->ErrorCode = HAL_ETH_ERROR_TIMEOUT;
        return HAL_ERROR;
    }
    heth->TxDescList.CurTxDesc = (heth->TxDescList.CurTxDesc + 1U) % ETH_TX_DESC_CNT;
    hw_tx_desc_idx = (hw_tx_desc_idx + 1U) % ETH_TX_DESC_CNT;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_ReadData(ETH_HandleTypeDef *heth, void **app_buff)
{
    uint8_t *delivered;
    uint8_t *replacement = NULL;
    assert(heth == active_eth && app_buff != NULL);
    eth_read_calls++;
    if (!pending_rx_ready || heth->RxDescList.RxDescIdx != hw_rx_desc_idx) {
        *app_buff = NULL;
        return HAL_ERROR;
    }
    pending_rx_ready = false;
    ring_idx = heth->RxDescList.RxDescIdx;
    delivered = ring_bufs[ring_idx];
    assert(delivered != NULL);
    memcpy(delivered, pending_rx_bytes, pending_rx_len);
    heth->RxDescList.pRxLastRxDesc = pending_rx_err;
    heth->RxDescList.pRxStart = NULL;
    heth->RxDescList.pRxEnd = NULL;
    rx_link_calls++;
    HAL_ETH_RxLinkCallback(&heth->RxDescList.pRxStart, &heth->RxDescList.pRxEnd,
                           delivered, pending_rx_len);
    ring_bufs[ring_idx] = NULL;
    active_ring_slots--;
    /* CubeF7 calls ETH_UpdateDescriptor() BEFORE returning pAppBuff to the caller! */
    rx_alloc_calls++;
    HAL_ETH_RxAllocateCallback(&replacement);
    if (replacement == NULL) {
        rx_alloc_nulls++;
    } else {
        assert(((uintptr_t)replacement & 31U) == 0U);
        ring_bufs[ring_idx] = replacement;
        active_ring_slots++;
    }
    ring_idx = (ring_idx + 1U) % ETH_RX_DESC_CNT;
    heth->RxDescList.RxDescIdx = ring_idx;
    hw_rx_desc_idx = (hw_rx_desc_idx + 1U) % ETH_RX_DESC_CNT;
    rx_inv_before_copy = dcache_inv_calls;
    *app_buff = heth->RxDescList.pRxStart;
    heth->RxDescList.pRxStart = NULL;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_ETH_GetRxDataErrorCode(const ETH_HandleTypeDef *heth,
                                             uint32_t *err_out)
{
    assert(heth == active_eth && err_out != NULL);
    *err_out = heth->RxDescList.pRxLastRxDesc;
    return HAL_OK;
}

uint32_t HAL_ETH_GetError(const ETH_HandleTypeDef *heth)
{
    return heth != NULL ? heth->ErrorCode : 0U;
}

void HAL_ETH_IRQHandler(ETH_HandleTypeDef *heth)
{
    assert(heth == active_eth && test_ipsr != 0U);
    eth_irq_calls++;
    if (sim_irq_rx_cplt) {
        sim_irq_rx_cplt = false;
        HAL_ETH_RxCpltCallback(heth);
    }
    if (sim_irq_fbes) {
        sim_irq_fbes = false;
        /* Mirror CubeF7 stm32f7xx_hal_eth.c:1984-1993 on Fatal Bus Error. */
        heth->ErrorCode |= HAL_ETH_ERROR_DMA;
        heth->DMAErrorCode = ETH_DMASR_FBES;
        heth->gState = HAL_ETH_STATE_ERROR;
        HAL_ETH_ErrorCallback(heth);
    }
    if (sim_irq_rbus) {
        sim_irq_rbus = false;
        heth->ErrorCode |= HAL_ETH_ERROR_DMA;
        heth->DMAErrorCode = ETH_DMASR_RBUS;
        HAL_ETH_ErrorCallback(heth);
    }
}

static void reset_env(void)
{
    memset(&test_core, 0, sizeof(test_core));
    test_core.CCR = SCB_CCR_DC_Msk;
    memset(&test_eth, 0, sizeof(test_eth));
    memset(test_eth_uid, 0, sizeof(test_eth_uid));
    test_primask = 0U;
    test_ipsr = 0U;
    test_basepri = 0U;
    test_faultmask = 0U;
    clk_gpioa = clk_gpioc = clk_gpiog = clk_eth = clk_eth_disable = clk_syscfg = 0U;
    pins_a = pins_c = pins_g = gpio_calls = 0U;
    ticks = 0U;
    fail_hal_init = fail_filter_set = fail_mac_set = fail_start_it = fail_tx = false;
    fail_tx_timeout_corrupt_tch = false;
    phy_reset_stuck = false;
    mdio_clk_calls = phy_reads = phy_writes = phy_reset_reads = last_bcr_written = 0U;
    bsr_read_idx = bsr_seq_len = 0U;
    memset(bsr_seq, 0, sizeof(bsr_seq));
    memset(phy_regs, 0, sizeof(phy_regs));
    phy_regs[TEST_PHY_ID1] = 0x0007U;
    phy_regs[TEST_PHY_ID2] = 0xC131U; /* LAN8742A */
    phy_regs[TEST_PHY_BSR] = 0x7809U; /* link down */
    phy_regs[TEST_PHY_SCSR] = 0x0018U; /* 100M Full */
    active_eth = NULL;
    eth_init_calls = eth_start_calls = eth_stop_calls = 0U;
    eth_tx_calls = eth_read_calls = eth_irq_calls = 0U;
    mac_set_calls = filter_set_calls = 0U;
    memset(&last_mac_conf, 0, sizeof(last_mac_conf));
    memset(&last_filter_conf, 0, sizeof(last_filter_conf));
    last_filter_conf.BroadcastFilter = ENABLE; /* verify driver clears it */
    nvic_enabled = false;
    nvic_disable_calls = 0U;
    nvic_priority = nvic_subpriority = nvic_clear_calls = 0U;
    dcache_clean_calls = dcache_inv_calls = dcache_clean_inv_calls = 0U;
    dcache_clean_before_tx = 0U;
    last_clean_addr = last_inv_addr = 0U;
    last_clean_size = last_inv_size = 0;
    ext_wake_calls = last_tx_len = last_tx_attrs = last_tx_csum = last_tx_crcpad = 0U;
    memset(last_tx_frame, 0, sizeof(last_tx_frame));
    memset(ring_bufs, 0, sizeof(ring_bufs));
    ring_idx = 0U;
    hw_tx_desc_idx = 0U;
    hw_rx_desc_idx = 0U;
    pending_rx_ready = false;
    pending_rx_len = 0U;
    pending_rx_err = 0U;
    rx_inv_before_copy = 0U;
    sim_irq_rx_cplt = false;
    sim_irq_fbes = false;
    sim_irq_rbus = false;
    rx_alloc_calls = rx_alloc_nulls = rx_link_calls = active_ring_slots = 0U;
}

static void expected_mac_from_uid(const uint8_t uid[12], uint8_t mac[6])
{
    uint32_t h = 2166136261U;
    size_t i;
    for (i = 0U; i < 12U; ++i) {
        h ^= uid[i];
        h *= 16777619U;
    }
    h ^= (h >> 24U);
    mac[0] = 0x02U;
    mac[1] = 0x53U;
    mac[2] = 0x59U;
    mac[3] = (uint8_t)(h >> 16U);
    mac[4] = (uint8_t)(h >> 8U);
    mac[5] = (uint8_t)h;
}

static void test_init_mac_and_link_down(void)
{
    static const uint8_t uid[12] = {
        0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U,
        0x77U, 0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU
    };
    uint8_t mac[6] = {0};
    uint8_t exp[6] = {0};
    EthNetDiagnostics diag;

    reset_env();
    memcpy(test_eth_uid, uid, sizeof(uid));
    expected_mac_from_uid(uid, exp);

    /* Calling init while cable is unplugged must succeed non-blockingly. */
    assert(eth_net_init());
    assert(eth_init_calls == 1U);
    assert(clk_gpioa == 1U && clk_gpioc == 1U && clk_gpiog == 1U);
    assert(clk_eth == 1U && clk_syscfg == 1U);
    assert(pins_a == (GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_7));
    assert(pins_c == (GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5));
    assert(pins_g == (GPIO_PIN_11 | GPIO_PIN_13 | GPIO_PIN_14));
    assert(mdio_clk_calls == 1U);
    assert(last_bcr_written == 0x1000U); /* auto-negotiation enabled after reset */
    assert(last_filter_conf.PassAllMulticast == ENABLE);
    assert(last_filter_conf.BroadcastFilter == DISABLE);
    assert(eth_start_calls == 0U);

    eth_net_get_mac(mac);
    assert(mac[0] == 0x02U && mac[1] == 0x53U && mac[2] == 0x59U);
    assert((mac[0] & 0x03U) == 0x02U); /* unicast, locally administered */
    assert(memcmp(mac, exp, 6U) == 0);
    assert(memcmp(active_eth->Init.MACAddr, exp, 6U) == 0);

    eth_net_get_diagnostics(&diag);
    assert(diag.ready && !diag.link_up);
    assert(diag.speed_mbps == 0U && !diag.full_duplex);
    assert(diag.phy_id == 0x0007C131U);
    assert(diag.rx_frames == 0U && diag.tx_frames == 0U);
    assert(diag.rx_drops == 0U && diag.tx_errors == 0U && diag.irq_count == 0U);
    assert(test_primask == 0U);

    /* Calling init again is idempotent. */
    assert(eth_net_init());
    assert(eth_init_calls == 1U);
    puts("PASS: eth-net init-mac-linkdown");
}

static void test_link_transitions_and_tx_rx(void)
{
    uint8_t tx_pkt[60];
    uint8_t rx_pkt[1600];
    uint8_t out_buf[1600];
    bool changed = false;
    uint32_t i;
    uint32_t clean_before;
    uint32_t inv_before;
    size_t got;
    EthNetDiagnostics diag;

    assert(eth_net_enable_task_sync());
    assert(nvic_enabled && nvic_priority == 6U && nvic_subpriority == 0U);
    assert(nvic_clear_calls == 1U);

    /* Still link-down. */
    assert(!eth_net_poll_link(&changed));
    assert(!changed && eth_start_calls == 0U);

    /* TX must fail cleanly while link is down. */
    memset(tx_pkt, 0xA5, sizeof(tx_pkt));
    assert(!eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    assert(eth_tx_calls == 0U);

    /* Link-down -> link-up with latched-low first BSR read and live-up second read. */
    bsr_read_idx = 0U;
    bsr_seq[0] = 0x7809U; /* latched link-down */
    bsr_seq[1] = 0x782DU; /* live link-up + auto-neg complete */
    bsr_seq_len = 2U;
    phy_regs[TEST_PHY_SCSR] = 0x0018U; /* 100M Full */
    assert(eth_net_poll_link(&changed));
    assert(changed);
    assert(mac_set_calls == 1U);
    assert(last_mac_conf.Speed == ETH_SPEED_100M);
    assert(last_mac_conf.DuplexMode == ETH_FULLDUPLEX_MODE);
    assert(last_filter_conf.PassAllMulticast == ENABLE);
    assert(last_filter_conf.BroadcastFilter == DISABLE);
    assert(eth_start_calls == 1U);
    assert(active_ring_slots == ETH_RX_DESC_CNT);

    eth_net_get_diagnostics(&diag);
    assert(diag.link_up && diag.speed_mbps == 100U && diag.full_duplex);

    /* TX argument validation + D-Cache clean before HAL_ETH_Transmit. */
    assert(!eth_net_tx_frame(NULL, 60U));
    assert(!eth_net_tx_frame(tx_pkt, 13U));
    assert(!eth_net_tx_frame(tx_pkt, ETH_MAX_PACKET_SIZE + 1U));
    clean_before = dcache_clean_calls;
    assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    assert(eth_tx_calls == 1U);
    assert(dcache_clean_calls == clean_before + 1U);
    assert(dcache_clean_before_tx == dcache_clean_calls);
    assert(last_clean_size == 64); /* 60 rounded up to 32-byte cache line */
    assert(last_tx_len == sizeof(tx_pkt));
    assert(memcmp(last_tx_frame, tx_pkt, sizeof(tx_pkt)) == 0);
    assert((last_tx_attrs & ETH_TX_PACKETS_FEATURES_CRCPAD) != 0U);
    assert(last_tx_crcpad == ETH_CRC_PAD_INSERT);
    assert((last_tx_attrs & ETH_TX_PACKETS_FEATURES_CSUM) != 0U);
    assert(last_tx_csum == ETH_CHECKSUM_DISABLE);

    /* Transmit failure increments tx_errors. */
    fail_tx = true;
    assert(!eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    fail_tx = false;

    /* RX 20 consecutive frames (> 6-slot pool) to prove zero leak and zero ring starvation. */
    for (i = 0U; i < 20U; ++i) {
        size_t flen = 64U + (i * 17U);
        memset(rx_pkt, (int)(i + 0x20U), flen);
        memcpy(pending_rx_bytes, rx_pkt, flen);
        pending_rx_len = (uint16_t)flen;
        pending_rx_err = 0U;
        pending_rx_ready = true;
        inv_before = dcache_inv_calls;
        got = eth_net_rx_frame(out_buf, sizeof(out_buf));
        assert(got == flen);
        assert(memcmp(out_buf, rx_pkt, flen) == 0);
        /* At least one invalidate in RxAllocateCallback and one before CPU copy. */
        assert(dcache_inv_calls >= inv_before + 2U);
        assert(active_ring_slots == ETH_RX_DESC_CNT);
        assert(rx_alloc_nulls == 0U);
    }

    /* RX hardware error drops frame and recycles slot. */
    pending_rx_len = 64U;
    pending_rx_err = ETH_DMARXDESC_CE;
    pending_rx_ready = true;
    assert(eth_net_rx_frame(out_buf, sizeof(out_buf)) == 0U);
    assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);

    /* Oversized frame for caller buffer drops and recycles slot. */
    pending_rx_len = 200U;
    pending_rx_err = 0U;
    pending_rx_ready = true;
    assert(eth_net_rx_frame(out_buf, 100U) == 0U);
    assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);

    /* Empty RX returns 0. */
    assert(eth_net_rx_frame(out_buf, sizeof(out_buf)) == 0U);

    /* IRQ path invokes console_signal_external_rx_from_isr(). */
    sim_irq_rx_cplt = true;
    test_ipsr = (uint32_t)ETH_IRQn + 16U;
    eth_net_irq();
    test_ipsr = 0U;
    assert(eth_irq_calls == 1U && ext_wake_calls == 1U);

    eth_net_get_diagnostics(&diag);
    assert(diag.tx_frames == 1U && diag.tx_errors == 1U);
    assert(diag.rx_frames == 20U && diag.rx_drops == 2U);
    assert(diag.irq_count == 1U);

    /* Transmit timeout recovery: clears TCH like CubeF7, recovers MAC/DMA, restores TCH & RX ring. */
    {
        uint32_t inits_before = eth_init_calls;
        uint32_t starts_before = eth_start_calls;
        uint32_t mdio_before = mdio_clk_calls;
        uint32_t filters_before = filter_set_calls;
        uint32_t mac_before = mac_set_calls;
        uint32_t nvic_dis_before = nvic_disable_calls;
        uint32_t tx_ok_before;
        uint32_t j;
        fail_tx_timeout_corrupt_tch = true;
        assert(!eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
        fail_tx_timeout_corrupt_tch = false;
        assert(nvic_disable_calls == nvic_dis_before + 1U);
        assert(eth_init_calls == inits_before + 1U);
        assert(mdio_clk_calls == mdio_before + 1U);
        assert(filter_set_calls == filters_before + 1U);
        assert(mac_set_calls == mac_before + 1U);
        assert(eth_start_calls == starts_before + 1U);
        assert(nvic_enabled && active_eth->gState == HAL_ETH_STATE_STARTED);
        for (j = 0U; j < ETH_TX_DESC_CNT; ++j) {
            assert((active_eth->Init.TxDesc[j].DESC0 & ETH_DMATXDESC_TCH) != 0U);
        }
        assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);
        assert(last_mac_conf.Speed == ETH_SPEED_100M);
        assert(last_mac_conf.DuplexMode == ETH_FULLDUPLEX_MODE);

        eth_net_get_diagnostics(&diag);
        tx_ok_before = diag.tx_frames;
        assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
        eth_net_get_diagnostics(&diag);
        assert(diag.tx_frames == tx_ok_before + 1U);
    }

    /* Non-fatal RBUS ErrorCallback wakes task without resetting MAC/DMA. */
    {
        uint32_t inits_before = eth_init_calls;
        uint32_t wakes_before = ext_wake_calls;
        sim_irq_rbus = true;
        test_ipsr = (uint32_t)ETH_IRQn + 16U;
        eth_net_irq();
        test_ipsr = 0U;
        assert(ext_wake_calls == wakes_before + 1U);
        assert(!eth_net_poll_link(&changed) || !changed);
        assert(eth_init_calls == inits_before);
    }

    /* Fatal Bus Error (ETH_DMASR_FBES / HAL_ETH_STATE_ERROR) recovery in poll_link (cable still up). */
    {
        uint32_t inits_before = eth_init_calls;
        uint32_t starts_before = eth_start_calls;
        uint32_t wakes_before = ext_wake_calls;
        uint32_t rx_before;
        uint32_t tx_before;
        nvic_enabled = false;
        sim_irq_fbes = true;
        test_ipsr = (uint32_t)ETH_IRQn + 16U;
        eth_net_irq();
        test_ipsr = 0U;
        assert(ext_wake_calls == wakes_before + 1U);
        assert(active_eth->gState == HAL_ETH_STATE_ERROR);

        bsr_read_idx = 0U;
        bsr_seq[0] = 0x782DU;
        bsr_seq[1] = 0x782DU;
        bsr_seq_len = 2U;
        phy_regs[TEST_PHY_SCSR] = 0x0018U;
        assert(eth_net_poll_link(&changed));
        assert(!changed); /* cable remained up across internal DMA recovery */
        assert(eth_init_calls == inits_before + 1U);
        assert(eth_start_calls == starts_before + 1U);
        assert(nvic_enabled && active_eth->gState == HAL_ETH_STATE_STARTED);
        assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);
        assert(last_filter_conf.PassAllMulticast == ENABLE);

        eth_net_get_diagnostics(&diag);
        rx_before = diag.rx_frames;
        tx_before = diag.tx_frames;
        assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
        memset(rx_pkt, 0x5CU, 64U);
        memcpy(pending_rx_bytes, rx_pkt, 64U);
        pending_rx_len = 64U;
        pending_rx_err = 0U;
        pending_rx_ready = true;
        assert(eth_net_rx_frame(out_buf, sizeof(out_buf)) == 64U);
        eth_net_get_diagnostics(&diag);
        assert(diag.tx_frames == tx_before + 1U && diag.rx_frames == rx_before + 1U);
    }

    /* FBES recovery when cable is unplugged reports link down with changed == true. */
    {
        uint32_t inits_before = eth_init_calls;
        nvic_enabled = false;
        sim_irq_fbes = true;
        test_ipsr = (uint32_t)ETH_IRQn + 16U;
        eth_net_irq();
        test_ipsr = 0U;

        bsr_read_idx = 0U;
        bsr_seq[0] = 0x7809U;
        bsr_seq[1] = 0x7809U;
        bsr_seq_len = 2U;
        assert(!eth_net_poll_link(&changed));
        assert(changed && eth_init_calls == inits_before + 1U);
        assert(nvic_enabled && active_eth->gState == HAL_ETH_STATE_READY);
        eth_net_get_diagnostics(&diag);
        assert(!diag.link_up && diag.speed_mbps == 0U && !diag.full_duplex);
    }

    /* TX-entry recovery when HAL_ETH_STATE_ERROR is latched before eth_net_tx_frame(). */
    {
        uint32_t inits_before;
        bsr_read_idx = 0U;
        bsr_seq[0] = 0x782DU;
        bsr_seq[1] = 0x782DU;
        bsr_seq_len = 2U;
        phy_regs[TEST_PHY_SCSR] = 0x0018U;
        assert(eth_net_poll_link(&changed) && changed);

        inits_before = eth_init_calls;
        nvic_enabled = false;
        sim_irq_fbes = true;
        test_ipsr = (uint32_t)ETH_IRQn + 16U;
        eth_net_irq();
        test_ipsr = 0U;
        assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
        assert(eth_init_calls == inits_before + 1U);
        assert(nvic_enabled && active_eth->gState == HAL_ETH_STATE_STARTED);
        assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);
    }

    /* Link-up -> link-down stops DMA cleanly. */
    {
        uint32_t stops_before = eth_stop_calls;
        bsr_read_idx = 0U;
        bsr_seq[0] = 0x7809U;
        bsr_seq[1] = 0x7809U;
        bsr_seq_len = 2U;
        assert(!eth_net_poll_link(&changed));
        assert(changed && eth_stop_calls == stops_before + 1U);
    }
    eth_net_get_diagnostics(&diag);
    assert(!diag.link_up && diag.speed_mbps == 0U && !diag.full_duplex);

    /* Verify 10M Half, 10M Full, and 100M Half decoding on subsequent plug events. */
    {
        static const struct {
            uint16_t scsr;
            uint32_t speed_mbps;
            uint32_t hal_speed;
            bool full_duplex;
            uint32_t hal_duplex;
        } modes[3] = {
            { 0x0004U, 10U,  ETH_SPEED_10M,  false, ETH_HALFDUPLEX_MODE },
            { 0x0014U, 10U,  ETH_SPEED_10M,  true,  ETH_FULLDUPLEX_MODE },
            { 0x0008U, 100U, ETH_SPEED_100M, false, ETH_HALFDUPLEX_MODE }
        };
        for (i = 0U; i < 3U; ++i) {
            bsr_read_idx = 0U;
            bsr_seq[0] = 0x782DU;
            bsr_seq[1] = 0x782DU;
            bsr_seq_len = 2U;
            phy_regs[TEST_PHY_SCSR] = modes[i].scsr;
            assert(eth_net_poll_link(&changed) && changed);
            assert(last_mac_conf.Speed == modes[i].hal_speed);
            assert(last_mac_conf.DuplexMode == modes[i].hal_duplex);
            eth_net_get_diagnostics(&diag);
            assert(diag.link_up && diag.speed_mbps == modes[i].speed_mbps &&
                   diag.full_duplex == modes[i].full_duplex);
            assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);

            bsr_read_idx = 0U;
            bsr_seq[0] = 0x7809U;
            bsr_seq[1] = 0x7809U;
            assert(!eth_net_poll_link(&changed) && changed);
        }
    }

    assert(test_primask == 0U);
    puts("PASS: eth-net link-transitions-tx-rx-dcache-pool-irq");
}

static void test_init_failures(void)
{
    EthNetDiagnostics diag;

    reset_env();
    assert(!eth_net_enable_task_sync());
    assert(!eth_net_poll_link(NULL));

    /* HAL_ETH_Init failure returns false cleanly. */
    fail_hal_init = true;
    assert(!eth_net_init());
    eth_net_get_diagnostics(&diag);
    assert(!diag.ready && diag.hal_status == HAL_ERROR);

    /* PHY soft-reset timeout returns false cleanly without hanging. */
    reset_env();
    phy_reset_stuck = true;
    assert(!eth_net_init());
    eth_net_get_diagnostics(&diag);
    assert(!diag.ready && diag.hal_status == HAL_TIMEOUT);

    /* MAC filter configuration failure returns false cleanly. */
    reset_env();
    fail_filter_set = true;
    assert(!eth_net_init());
    eth_net_get_diagnostics(&diag);
    assert(!diag.ready && diag.hal_status == HAL_ERROR);

    puts("PASS: eth-net init-failures");
}

static void test_uid_variation_child(void)
{
    static const uint8_t uid_a[12] = {
        0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U,
        0x77U, 0x88U, 0x99U, 0xAAU, 0xBBU, 0xCCU
    };
    static const uint8_t uid_b[12] = {
        0xFEU, 0xEDU, 0xFAU, 0xCEU, 0x01U, 0x23U,
        0x45U, 0x67U, 0x89U, 0xABU, 0xCDU, 0xEFU
    };
    uint8_t exp_a[6] = {0};
    uint8_t exp_b[6] = {0};
    uint8_t mac_b[6] = {0};

    reset_env();
    memcpy(test_eth_uid, uid_b, sizeof(uid_b));
    expected_mac_from_uid(uid_a, exp_a);
    expected_mac_from_uid(uid_b, exp_b);
    assert(eth_net_init());
    eth_net_get_mac(mac_b);
    assert(mac_b[0] == 0x02U && mac_b[1] == 0x53U && mac_b[2] == 0x59U);
    assert(memcmp(mac_b, exp_b, 6U) == 0);
    assert(memcmp(mac_b, exp_a, 6U) != 0);
    puts("PASS: eth-net uid-variation");
}

static void test_hotplug_descriptor_reset_child(void)
{
    uint8_t tx_pkt[64];
    uint8_t rx_pkt[96];
    uint8_t out_buf[256];
    bool changed = false;
    uint32_t phy_writes_after_init;
    uint32_t inits_before;
    uint32_t stops_before;
    uint32_t clean_inv_before;
    uint32_t starts_before;
    uint32_t i;
    EthNetDiagnostics diag;

    reset_env();
    assert(eth_net_init());
    assert(eth_net_enable_task_sync());
    phy_writes_after_init = phy_writes;

    /* First link-up arms DMA descriptors starting at index 0. */
    bsr_read_idx = 0U;
    bsr_seq[0] = 0x782DU;
    bsr_seq[1] = 0x782DU;
    bsr_seq_len = 2U;
    phy_regs[TEST_PHY_SCSR] = 0x0018U;
    assert(eth_net_poll_link(&changed) && changed);
    assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);

    /* Advance both TX and RX descriptor indices to non-zero (1). */
    memset(tx_pkt, 0x3CU, sizeof(tx_pkt));
    assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    assert(active_eth->TxDescList.CurTxDesc == 1U && hw_tx_desc_idx == 1U);

    memset(rx_pkt, 0x7AU, sizeof(rx_pkt));
    memcpy(pending_rx_bytes, rx_pkt, sizeof(rx_pkt));
    pending_rx_len = (uint16_t)sizeof(rx_pkt);
    pending_rx_err = 0U;
    pending_rx_ready = true;
    assert(eth_net_rx_frame(out_buf, sizeof(out_buf)) == sizeof(rx_pkt));
    assert(memcmp(out_buf, rx_pkt, sizeof(rx_pkt)) == 0);
    assert(active_eth->RxDescList.RxDescIdx == 1U && hw_rx_desc_idx == 1U);

    /* Cable unplug: re-inits MAC/DMA and resets RX pool without resetting PHY. */
    inits_before = eth_init_calls;
    stops_before = eth_stop_calls;
    clean_inv_before = dcache_clean_inv_calls;
    bsr_read_idx = 0U;
    bsr_seq[0] = 0x7809U;
    bsr_seq[1] = 0x7809U;
    bsr_seq_len = 2U;
    assert(!eth_net_poll_link(&changed) && changed);
    assert(eth_stop_calls == stops_before + 1U);
    assert(eth_init_calls == inits_before + 1U);
    assert(dcache_clean_inv_calls == clean_inv_before + 1U);
    assert(phy_writes == phy_writes_after_init);
    assert(active_eth->TxDescList.CurTxDesc == 0U && hw_tx_desc_idx == 0U);
    assert(active_eth->RxDescList.RxDescIdx == 0U && hw_rx_desc_idx == 0U);
    assert(active_ring_slots == 0U && active_eth->gState == HAL_ETH_STATE_READY);

    /* Cable replug: restarts cleanly from index 0 with zero TX errors and full RX pool. */
    starts_before = eth_start_calls;
    bsr_read_idx = 0U;
    bsr_seq[0] = 0x782DU;
    bsr_seq[1] = 0x782DU;
    bsr_seq_len = 2U;
    phy_regs[TEST_PHY_SCSR] = 0x0018U;
    assert(eth_net_poll_link(&changed) && changed);
    assert(eth_start_calls == starts_before + 1U);
    assert(phy_writes == phy_writes_after_init);
    assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);

    /* Immediate TX and multi-frame RX (> ring size) succeed with tx_errors == 0. */
    assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    assert(eth_net_tx_frame(tx_pkt, sizeof(tx_pkt)));
    assert(active_eth->TxDescList.CurTxDesc == 2U && hw_tx_desc_idx == 2U);
    for (i = 0U; i < ETH_RX_DESC_CNT + 2U; ++i) {
        memset(rx_pkt, (int)(0x40U + i), sizeof(rx_pkt));
        memcpy(pending_rx_bytes, rx_pkt, sizeof(rx_pkt));
        pending_rx_len = (uint16_t)sizeof(rx_pkt);
        pending_rx_err = 0U;
        pending_rx_ready = true;
        assert(eth_net_rx_frame(out_buf, sizeof(out_buf)) == sizeof(rx_pkt));
        assert(memcmp(out_buf, rx_pkt, sizeof(rx_pkt)) == 0);
        assert(active_ring_slots == ETH_RX_DESC_CNT && rx_alloc_nulls == 0U);
    }

    eth_net_get_diagnostics(&diag);
    assert(diag.link_up && diag.tx_errors == 0U && diag.rx_drops == 0U);
    assert(diag.tx_frames == 3U && diag.rx_frames == 1U + ETH_RX_DESC_CNT + 2U);
    puts("PASS: eth-net hotplug-descriptor-reset");
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "uid-b") == 0) {
        test_uid_variation_child();
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "hotplug") == 0) {
        test_hotplug_descriptor_reset_child();
        return 0;
    }
    test_init_failures();
    test_init_mac_and_link_down();
    test_link_transitions_and_tx_rx();
    assert(_spawnl(_P_WAIT, argv[0], argv[0], "uid-b", (char *)NULL) == 0);
    assert(_spawnl(_P_WAIT, argv[0], argv[0], "hotplug", (char *)NULL) == 0);
    puts("PASS: eth-net all cases");
    return 0;
}
