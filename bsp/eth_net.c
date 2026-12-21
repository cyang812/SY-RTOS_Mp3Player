#include "eth_net.h"
#include <string.h>
#include "console.h"
#include "stm32f7xx_hal.h"

#define ETH_NET_PHY_ADDR              0U
#define ETH_NET_PHY_BCR               0x00U
#define ETH_NET_PHY_BSR               0x01U
#define ETH_NET_PHY_ID1               0x02U
#define ETH_NET_PHY_ID2               0x03U
#define ETH_NET_PHY_SCSR              0x1FU

#define ETH_NET_PHY_BCR_RESET         0x8000U
#define ETH_NET_PHY_BCR_AUTONEG       0x1000U
#define ETH_NET_PHY_BSR_LINK          0x0004U
#define ETH_NET_PHY_BSR_AN_DONE       0x0020U
#define ETH_NET_PHY_SCSR_MODE_MASK    0x001CU
#define ETH_NET_PHY_SCSR_10M_HALF     0x0004U
#define ETH_NET_PHY_SCSR_10M_FULL     0x0014U
#define ETH_NET_PHY_SCSR_100M_HALF    0x0008U
#define ETH_NET_PHY_SCSR_100M_FULL    0x0018U

#define ETH_NET_PHY_RESET_TIMEOUT_MS  500U
#define ETH_NET_TX_TIMEOUT_MS         50U
#define ETH_NET_IRQ_PRIORITY          6U
#define ETH_NET_UID_BYTES             12U
#define ETH_NET_DCACHE_LINE           32U
#define ETH_NET_MIN_FRAME_LEN         14U
#define ETH_NET_BUF_SIZE              1536U
/* 4 buffers owned by DMA RX descriptors + 2 spare so HAL_ETH_ReadData() can always re-arm immediately. */
#define ETH_NET_RX_POOL_CNT           6U
/* HAL_ETH_Transmit() is synchronous per frame, so 1 aligned TX bounce slot suffices. */
#define ETH_NET_TX_BUF_CNT            1U

typedef struct {
    uint8_t *buf;
    uint16_t len;
    bool in_use;
    int8_t next;
} EthRxSlot;

static ETH_HandleTypeDef heth;
static uint8_t mac_addr[6];
static EthRxSlot rx_pool[ETH_NET_RX_POOL_CNT];
static volatile EthNetDiagnostics diagnostics;
static volatile bool error_recovery_needed;
static bool task_sync_enabled;
static uint32_t last_hal_speed = ETH_SPEED_100M;
static uint32_t last_hal_duplex = ETH_FULLDUPLEX_MODE;

/* 4 RX + 4 TX descriptors = 320 B in non-cacheable .dma region. */
#ifdef __ICCARM__
#pragma location = ".dma"
#pragma data_alignment = 32
static ETH_DMADescTypeDef rx_desc[ETH_RX_DESC_CNT];
#pragma location = ".dma"
#pragma data_alignment = 32
static ETH_DMADescTypeDef tx_desc[ETH_TX_DESC_CNT];
#pragma data_alignment = 32
static uint8_t rx_buf[ETH_NET_RX_POOL_CNT][ETH_NET_BUF_SIZE];
#pragma data_alignment = 32
static uint8_t tx_buf[ETH_NET_TX_BUF_CNT][ETH_NET_BUF_SIZE];
#elif defined(_MSC_VER)
__declspec(align(32)) static ETH_DMADescTypeDef rx_desc[ETH_RX_DESC_CNT];
__declspec(align(32)) static ETH_DMADescTypeDef tx_desc[ETH_TX_DESC_CNT];
__declspec(align(32)) static uint8_t rx_buf[ETH_NET_RX_POOL_CNT][ETH_NET_BUF_SIZE];
__declspec(align(32)) static uint8_t tx_buf[ETH_NET_TX_BUF_CNT][ETH_NET_BUF_SIZE];
#else
static ETH_DMADescTypeDef rx_desc[ETH_RX_DESC_CNT] __attribute__((aligned(32)));
static ETH_DMADescTypeDef tx_desc[ETH_TX_DESC_CNT] __attribute__((aligned(32)));
static uint8_t rx_buf[ETH_NET_RX_POOL_CNT][ETH_NET_BUF_SIZE] __attribute__((aligned(32)));
static uint8_t tx_buf[ETH_NET_TX_BUF_CNT][ETH_NET_BUF_SIZE] __attribute__((aligned(32)));
#endif

static void record_hal_failure(HAL_StatusTypeDef status, uint32_t error)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    diagnostics.hal_status = (uint32_t)status;
    diagnostics.hal_error = error;
    __set_PRIMASK(mask);
}

static bool dcache_range_bounds(const void *addr, size_t len,
                                uintptr_t *start_out, int32_t *size_out)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t aligned_start;
    uintptr_t aligned_end;
    if (addr == NULL || len == 0U || (SCB->CCR & SCB_CCR_DC_Msk) == 0U) {
        return false;
    }
    start = (uintptr_t)addr;
    end = start + len;
    if (end < start) {
        return false;
    }
    aligned_start = start & ~(uintptr_t)(ETH_NET_DCACHE_LINE - 1U);
    aligned_end = (end + (ETH_NET_DCACHE_LINE - 1U)) & ~(uintptr_t)(ETH_NET_DCACHE_LINE - 1U);
    if (aligned_end < end) {
        return false;
    }
    *start_out = aligned_start;
    *size_out = (int32_t)(aligned_end - aligned_start);
    return true;
}

static void dcache_clean(const void *addr, size_t len)
{
    uintptr_t aligned_start;
    int32_t size;
    if (dcache_range_bounds(addr, len, &aligned_start, &size)) {
        SCB_CleanDCache_by_Addr((uint32_t *)aligned_start, size);
        __DSB();
    }
}

static void dcache_invalidate(void *addr, size_t len)
{
    uintptr_t aligned_start;
    int32_t size;
    if (dcache_range_bounds(addr, len, &aligned_start, &size)) {
        SCB_InvalidateDCache_by_Addr((uint32_t *)aligned_start, size);
        __DSB();
    }
}

static void dcache_clean_invalidate(void *addr, size_t len)
{
    uintptr_t aligned_start;
    int32_t size;
    if (dcache_range_bounds(addr, len, &aligned_start, &size)) {
        SCB_CleanInvalidateDCache_by_Addr((uint32_t *)aligned_start, size);
        __DSB();
    }
}

static void derive_mac_from_uid(uint8_t out[6])
{
    const volatile uint8_t *uid = (const volatile uint8_t *)(uintptr_t)UID_BASE;
    uint32_t hash = 2166136261U;
    uint32_t i;
    for (i = 0U; i < ETH_NET_UID_BYTES; ++i) {
        hash ^= (uint32_t)uid[i];
        hash *= 16777619U;
    }
    hash ^= (hash >> 24U);
    out[0] = 0x02U; /* locally administered, unicast */
    out[1] = 0x53U; /* 'S' */
    out[2] = 0x59U; /* 'Y' */
    out[3] = (uint8_t)(hash >> 16U);
    out[4] = (uint8_t)(hash >> 8U);
    out[5] = (uint8_t)hash;
}

static int find_rx_slot(const uint8_t *buf)
{
    uint32_t i;
    for (i = 0U; i < ETH_NET_RX_POOL_CNT; ++i) {
        if (rx_pool[i].buf == buf) {
            return (int)i;
        }
    }
    return -1;
}

static void reset_rx_pool(void)
{
    uint32_t i;
    for (i = 0U; i < ETH_NET_RX_POOL_CNT; ++i) {
        rx_pool[i].buf = rx_buf[i];
        rx_pool[i].len = 0U;
        rx_pool[i].in_use = false;
        rx_pool[i].next = -1;
    }
    /* Ensure no dirty startup zero-fill lines remain in D-Cache over RX buffers. */
    dcache_clean_invalidate(rx_buf, sizeof(rx_buf));
}

static void free_rx_chain(EthRxSlot *head)
{
    EthRxSlot *slot = head;
    while (slot != NULL) {
        int8_t next = slot->next;
        slot->next = -1;
        slot->len = 0U;
        slot->in_use = false;
        slot = (next >= 0 && (uint32_t)next < ETH_NET_RX_POOL_CNT) ? &rx_pool[next] : NULL;
    }
}

static bool configure_multicast_filter(void)
{
    ETH_MACFilterConfigTypeDef filter;
    HAL_StatusTypeDef status;
    memset(&filter, 0, sizeof(filter));
    status = HAL_ETH_GetMACFilterConfig(&heth, &filter);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }
    /* Allow mDNS multicast (01:00:5E:00:00:FB) and keep broadcasts enabled (DHCP/ARP). */
    filter.PassAllMulticast = ENABLE;
    filter.BroadcastFilter = DISABLE;
    status = HAL_ETH_SetMACFilterConfig(&heth, &filter);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }
    return true;
}

static bool decode_phy_link_mode(uint32_t scsr, uint32_t *speed_mbps, bool *full_duplex,
                                 uint32_t *hal_speed, uint32_t *hal_duplex)
{
    switch (scsr & ETH_NET_PHY_SCSR_MODE_MASK) {
    case ETH_NET_PHY_SCSR_10M_HALF:
        *speed_mbps = 10U;
        *full_duplex = false;
        *hal_speed = ETH_SPEED_10M;
        *hal_duplex = ETH_HALFDUPLEX_MODE;
        return true;
    case ETH_NET_PHY_SCSR_10M_FULL:
        *speed_mbps = 10U;
        *full_duplex = true;
        *hal_speed = ETH_SPEED_10M;
        *hal_duplex = ETH_FULLDUPLEX_MODE;
        return true;
    case ETH_NET_PHY_SCSR_100M_HALF:
        *speed_mbps = 100U;
        *full_duplex = false;
        *hal_speed = ETH_SPEED_100M;
        *hal_duplex = ETH_HALFDUPLEX_MODE;
        return true;
    case ETH_NET_PHY_SCSR_100M_FULL:
        *speed_mbps = 100U;
        *full_duplex = true;
        *hal_speed = ETH_SPEED_100M;
        *hal_duplex = ETH_FULLDUPLEX_MODE;
        return true;
    default:
        return false;
    }
}

void HAL_ETH_MspInit(ETH_HandleTypeDef *eth)
{
    GPIO_InitTypeDef gpio = {0};
    if (eth == NULL || eth->Instance != ETH) {
        return;
    }

    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();
    __HAL_RCC_ETH_CLK_ENABLE();
    __HAL_RCC_SYSCFG_CLK_ENABLE();

    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF11_ETH;

    /* PA1=REF_CLK, PA2=MDIO, PA7=CRS_DV; leaves PA9 (UART) and PA11/PA12 (USB) untouched. */
    gpio.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_7;
    HAL_GPIO_Init(GPIOA, &gpio);

    /* PC1=MDC, PC4=RXD0, PC5=RXD1; leaves PC8..PC13 (SDMMC1) untouched. */
    gpio.Pin = GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5;
    HAL_GPIO_Init(GPIOC, &gpio);

    /* PG11=TX_EN, PG13=TXD0, PG14=TXD1; leaves PG12 (LTDC) untouched. */
    gpio.Pin = GPIO_PIN_11 | GPIO_PIN_13 | GPIO_PIN_14;
    HAL_GPIO_Init(GPIOG, &gpio);
}

void HAL_ETH_MspDeInit(ETH_HandleTypeDef *eth)
{
    if (eth != NULL && eth->Instance == ETH) {
        __HAL_RCC_ETH_CLK_DISABLE();
    }
}

void HAL_ETH_RxAllocateCallback(uint8_t **buff)
{
    uint32_t i;
    if (buff == NULL) {
        return;
    }
    for (i = 0U; i < ETH_NET_RX_POOL_CNT; ++i) {
        if (!rx_pool[i].in_use) {
            rx_pool[i].in_use = true;
            rx_pool[i].len = 0U;
            rx_pool[i].next = -1;
            dcache_invalidate(rx_pool[i].buf, ETH_NET_BUF_SIZE);
            *buff = rx_pool[i].buf;
            return;
        }
    }
    diagnostics.rx_drops++;
    *buff = NULL;
}

void HAL_ETH_RxLinkCallback(void **pStart, void **pEnd, uint8_t *buff, uint16_t Length)
{
    int idx;
    if (pStart == NULL || pEnd == NULL || buff == NULL) {
        return;
    }
    idx = find_rx_slot(buff);
    if (idx < 0) {
        return;
    }
    rx_pool[idx].len = Length;
    rx_pool[idx].next = -1;
    if (*pStart == NULL) {
        *pStart = &rx_pool[idx];
        *pEnd = &rx_pool[idx];
    } else {
        EthRxSlot *tail = (EthRxSlot *)(*pEnd);
        tail->next = (int8_t)idx;
        *pEnd = &rx_pool[idx];
    }
}

void HAL_ETH_RxCpltCallback(ETH_HandleTypeDef *eth)
{
    if (eth == &heth) {
        console_signal_external_rx_from_isr();
    }
}

void HAL_ETH_ErrorCallback(ETH_HandleTypeDef *eth)
{
    if (eth == &heth) {
        diagnostics.hal_error = HAL_ETH_GetError(eth);
        if (eth->gState == HAL_ETH_STATE_ERROR ||
            (eth->DMAErrorCode & ETH_DMASR_FBES) != 0U) {
            error_recovery_needed = true;
        }
        console_signal_external_rx_from_isr();
    }
}

static bool recover_mac_dma(bool restore_started)
{
    HAL_StatusTypeDef status;
    bool ok = false;

    if (task_sync_enabled) {
        HAL_NVIC_DisableIRQ(ETH_IRQn);
        __DSB();
        __ISB();
    }

    error_recovery_needed = false;
    if (heth.gState == HAL_ETH_STATE_STARTED) {
        (void)HAL_ETH_Stop_IT(&heth);
    }
    heth.RxDescList.pRxStart = NULL;
    heth.RxDescList.pRxEnd = NULL;
    reset_rx_pool();

    memset(&heth, 0, sizeof(heth));
    heth.Instance = ETH;
    heth.Init.MACAddr = mac_addr;
    heth.Init.MediaInterface = HAL_ETH_RMII_MODE;
    heth.Init.TxDesc = tx_desc;
    heth.Init.RxDesc = rx_desc;
    heth.Init.RxBuffLen = ETH_NET_BUF_SIZE;

    status = HAL_ETH_Init(&heth);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        goto done;
    }

    HAL_ETH_SetMDIOClockRange(&heth);
    if (!configure_multicast_filter()) {
        goto done;
    }

    if (restore_started) {
        ETH_MACConfigTypeDef macconf;
        memset(&macconf, 0, sizeof(macconf));
        status = HAL_ETH_GetMACConfig(&heth, &macconf);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            goto done;
        }
        macconf.Speed = last_hal_speed;
        macconf.DuplexMode = last_hal_duplex;
        status = HAL_ETH_SetMACConfig(&heth, &macconf);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            goto done;
        }
        status = HAL_ETH_Start_IT(&heth);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            goto done;
        }
    }
    ok = true;

done:
    if (!ok) {
        error_recovery_needed = true;
        diagnostics.link_up = false;
        diagnostics.speed_mbps = 0U;
        diagnostics.full_duplex = false;
    } else if (!restore_started) {
        diagnostics.link_up = false;
    }
    if (task_sync_enabled) {
        HAL_NVIC_ClearPendingIRQ(ETH_IRQn);
        HAL_NVIC_EnableIRQ(ETH_IRQn);
    }
    return ok;
}

bool eth_net_init(void)
{
    HAL_StatusTypeDef status;
    uint32_t id1 = 0U;
    uint32_t id2 = 0U;
    uint32_t bcr = 0U;
    uint32_t start_tick;

    if (diagnostics.ready) {
        return true;
    }

    memset((void *)&diagnostics, 0, sizeof(diagnostics));
    error_recovery_needed = false;
    task_sync_enabled = false;
    derive_mac_from_uid(mac_addr);
    reset_rx_pool();

    memset(&heth, 0, sizeof(heth));
    heth.Instance = ETH;
    heth.Init.MACAddr = mac_addr;
    heth.Init.MediaInterface = HAL_ETH_RMII_MODE;
    heth.Init.TxDesc = tx_desc;
    heth.Init.RxDesc = rx_desc;
    heth.Init.RxBuffLen = ETH_NET_BUF_SIZE;

    status = HAL_ETH_Init(&heth);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }

    /* CubeF7 HAL_ETH_Init() leaves MACMIIAR CR at reset value (too fast at 216 MHz HCLK). */
    HAL_ETH_SetMDIOClockRange(&heth);

    if (!configure_multicast_filter()) {
        return false;
    }

    status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_ID1, &id1);
    if (status == HAL_OK) {
        status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_ID2, &id2);
    }
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }
    diagnostics.phy_id = ((id1 & 0xFFFFU) << 16U) | (id2 & 0xFFFFU);

    status = HAL_ETH_WritePHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_BCR,
                                      ETH_NET_PHY_BCR_RESET);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }
    start_tick = HAL_GetTick();
    do {
        status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_BCR, &bcr);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            return false;
        }
        if ((bcr & ETH_NET_PHY_BCR_RESET) == 0U) {
            break;
        }
    } while ((HAL_GetTick() - start_tick) <= ETH_NET_PHY_RESET_TIMEOUT_MS);

    if ((bcr & ETH_NET_PHY_BCR_RESET) != 0U) {
        record_hal_failure(HAL_TIMEOUT, HAL_ETH_ERROR_TIMEOUT);
        return false;
    }

    status = HAL_ETH_WritePHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_BCR,
                                      ETH_NET_PHY_BCR_AUTONEG);
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        return false;
    }

    diagnostics.ready = true;
    diagnostics.link_up = false;
    diagnostics.speed_mbps = 0U;
    diagnostics.full_duplex = false;
    return true;
}

bool eth_net_enable_task_sync(void)
{
    if (!diagnostics.ready) {
        return false;
    }
    task_sync_enabled = true;
    HAL_NVIC_SetPriority(ETH_IRQn, ETH_NET_IRQ_PRIORITY, 0U);
    HAL_NVIC_ClearPendingIRQ(ETH_IRQn);
    HAL_NVIC_EnableIRQ(ETH_IRQn);
    return true;
}

void eth_net_get_mac(uint8_t mac[6])
{
    if (mac == NULL) {
        return;
    }
    memcpy(mac, mac_addr, sizeof(mac_addr));
}

bool eth_net_poll_link(bool *changed_out)
{
    uint32_t bsr1 = 0U;
    uint32_t bsr2 = 0U;
    HAL_StatusTypeDef status;
    bool was_up;
    bool recovered = false;
    bool now_up;

    if (changed_out != NULL) {
        *changed_out = false;
    }
    if (!diagnostics.ready) {
        return false;
    }

    was_up = diagnostics.link_up;
    if (error_recovery_needed || heth.gState == HAL_ETH_STATE_ERROR) {
        if (!recover_mac_dma(false)) {
            if (was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        recovered = true;
    }

    /* LAN8742A BSR link bit is latched-low: read twice for live state. */
    status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_BSR, &bsr1);
    if (status == HAL_OK) {
        status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_BSR, &bsr2);
    }
    if (status != HAL_OK) {
        record_hal_failure(status, HAL_ETH_GetError(&heth));
        if (recovered && was_up && changed_out != NULL) {
            *changed_out = true;
        }
        return diagnostics.link_up;
    }
    (void)bsr1;

    now_up = ((bsr2 & ETH_NET_PHY_BSR_LINK) != 0U) &&
             ((bsr2 & ETH_NET_PHY_BSR_AN_DONE) != 0U);

    if (now_up && !diagnostics.link_up) {
        uint32_t scsr = 0U;
        uint32_t speed_mbps = 0U;
        uint32_t hal_speed = 0U;
        uint32_t hal_duplex = 0U;
        bool full_duplex = false;
        ETH_MACConfigTypeDef macconf;

        status = HAL_ETH_ReadPHYRegister(&heth, ETH_NET_PHY_ADDR, ETH_NET_PHY_SCSR, &scsr);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        if (!decode_phy_link_mode(scsr, &speed_mbps, &full_duplex, &hal_speed, &hal_duplex)) {
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        memset(&macconf, 0, sizeof(macconf));
        status = HAL_ETH_GetMACConfig(&heth, &macconf);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        macconf.Speed = hal_speed;
        macconf.DuplexMode = hal_duplex;
        status = HAL_ETH_SetMACConfig(&heth, &macconf);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        if (!configure_multicast_filter()) {
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        status = HAL_ETH_Start_IT(&heth);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
            if (recovered && was_up && changed_out != NULL) {
                *changed_out = true;
            }
            return false;
        }
        last_hal_speed = hal_speed;
        last_hal_duplex = hal_duplex;
        diagnostics.link_up = true;
        diagnostics.speed_mbps = speed_mbps;
        diagnostics.full_duplex = full_duplex;
        if (changed_out != NULL && !was_up) {
            *changed_out = true;
        }
    } else if (!now_up && diagnostics.link_up) {
        status = HAL_ETH_Stop_IT(&heth);
        if (status != HAL_OK) {
            record_hal_failure(status, HAL_ETH_GetError(&heth));
        }
        if (heth.RxDescList.pRxStart != NULL) {
            free_rx_chain((EthRxSlot *)heth.RxDescList.pRxStart);
            heth.RxDescList.pRxStart = NULL;
            heth.RxDescList.pRxEnd = NULL;
        }
        diagnostics.link_up = false;
        diagnostics.speed_mbps = 0U;
        diagnostics.full_duplex = false;
        if (changed_out != NULL) {
            *changed_out = true;
        }
    } else if (!now_up && recovered && was_up) {
        diagnostics.speed_mbps = 0U;
        diagnostics.full_duplex = false;
        if (changed_out != NULL) {
            *changed_out = true;
        }
    }

    return diagnostics.link_up;
}

size_t eth_net_rx_frame(uint8_t *dst, size_t cap)
{
    void *app_buf = NULL;
    EthRxSlot *head;
    uint32_t rx_err = 0U;
    size_t frame_len;

    if (!diagnostics.ready || !diagnostics.link_up || dst == NULL || cap == 0U) {
        return 0U;
    }
    if (HAL_ETH_ReadData(&heth, &app_buf) != HAL_OK || app_buf == NULL) {
        return 0U;
    }

    head = (EthRxSlot *)app_buf;
    if (HAL_ETH_GetRxDataErrorCode(&heth, &rx_err) == HAL_OK && rx_err != 0U) {
        free_rx_chain(head);
        diagnostics.rx_drops++;
        return 0U;
    }
    frame_len = head->len;
    if (head->next >= 0 || frame_len == 0U || frame_len > cap || frame_len > ETH_NET_BUF_SIZE) {
        free_rx_chain(head);
        diagnostics.rx_drops++;
        return 0U;
    }

    dcache_invalidate(head->buf, frame_len);
    memcpy(dst, head->buf, frame_len);
    free_rx_chain(head);
    diagnostics.rx_frames++;
    return frame_len;
}

bool eth_net_tx_frame(const uint8_t *frame, size_t len)
{
    ETH_BufferTypeDef tx_seg;
    ETH_TxPacketConfigTypeDef tx_cfg;
    HAL_StatusTypeDef status;

    if (!diagnostics.ready || !diagnostics.link_up ||
        frame == NULL || len < ETH_NET_MIN_FRAME_LEN || len > ETH_MAX_PACKET_SIZE) {
        return false;
    }

    if (error_recovery_needed || heth.gState == HAL_ETH_STATE_ERROR) {
        if (!recover_mac_dma(true)) {
            diagnostics.tx_errors++;
            return false;
        }
    }

    memcpy(tx_buf[0], frame, len);
    dcache_clean(tx_buf[0], len);

    tx_seg.buffer = tx_buf[0];
    tx_seg.len = (uint32_t)len;
    tx_seg.next = NULL;

    memset(&tx_cfg, 0, sizeof(tx_cfg));
    /* Software stack computes checksums; bypass HW insertion and let MAC append CRC/pad. */
    tx_cfg.Attributes = ETH_TX_PACKETS_FEATURES_CRCPAD | ETH_TX_PACKETS_FEATURES_CSUM;
    tx_cfg.ChecksumCtrl = ETH_CHECKSUM_DISABLE;
    tx_cfg.CRCPadCtrl = ETH_CRC_PAD_INSERT;
    tx_cfg.Length = (uint32_t)len;
    tx_cfg.TxBuffer = &tx_seg;

    status = HAL_ETH_Transmit(&heth, &tx_cfg, ETH_NET_TX_TIMEOUT_MS);
    if (status != HAL_OK) {
        uint32_t err = HAL_ETH_GetError(&heth);
        record_hal_failure(status, err);
        diagnostics.tx_errors++;
        if (status == HAL_TIMEOUT ||
            (err & (HAL_ETH_ERROR_TIMEOUT | HAL_ETH_ERROR_DMA)) != 0U ||
            heth.gState == HAL_ETH_STATE_ERROR) {
            (void)recover_mac_dma(true);
        }
        return false;
    }
    diagnostics.tx_frames++;
    return true;
}

void eth_net_irq(void)
{
    if (!diagnostics.ready) {
        return;
    }
    diagnostics.irq_count++;
    HAL_ETH_IRQHandler(&heth);
}

void eth_net_get_diagnostics(EthNetDiagnostics *out)
{
    uint32_t mask;
    if (out == NULL) {
        return;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    *out = diagnostics;
    __set_PRIMASK(mask);
}
