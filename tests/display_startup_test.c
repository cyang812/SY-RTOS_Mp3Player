#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "control_bus.h"
#include "boot_splash.h"
#include "display.h"
#include "os.h"
#include "stm32f7xx_hal.h"
#include "stm32746g_discovery_qspi.h"
#include "stm32746g_discovery_sdram.h"

TestCoreControl test_core;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;
FMC_Bank1_TypeDef test_fmc_bank1;
LTDC_TypeDef test_ltdc;
LTDC_Layer_TypeDef test_ltdc_layer[2];
DMA2D_TypeDef test_dma2d;
QUADSPI_TypeDef test_quadspi;
uint32_t test_bkpsram[1024];
QSPI_HandleTypeDef QSPIHandle;
typedef enum {
    CACHE_TRACE_NONE = 0,
    CACHE_TRACE_CLEAN,
    CACHE_TRACE_DMA2D_START,
    CACHE_TRACE_INV
} CacheTraceKind;
typedef struct {
    CacheTraceKind kind;
    uintptr_t addr;
    int32_t size;
} CacheTraceEntry;
static CacheTraceEntry cache_trace[32];
static size_t cache_trace_count;
static uint32_t cpsr_reads;
static uint32_t dcache_clean_calls;
static uintptr_t dcache_clean_last_addr;
static int32_t dcache_clean_last_size;
static uint32_t dcache_inv_calls;
static uintptr_t dcache_inv_last_addr;
static int32_t dcache_inv_last_size;
static uint32_t dcache_clean_inv_calls;
static uint32_t os_event_inits;
static uint32_t os_event_clears;
static uint32_t os_event_sets_from_isr;
static uint32_t os_event_waits;
static uint32_t os_mutex_inits;
static uint32_t os_mutex_locks;
static uint32_t os_mutex_unlocks;
static bool os_mutex_locked;
static bool clear_ota_quiesced_on_mutex_lock;
static uint32_t vsync_event_sets_from_isr;
static uint32_t vsync_event_waits;
static uint32_t dma2d_event_sets_from_isr;
static uint32_t dma2d_event_waits;
static uint32_t os_event_early_wakeups;
static bool simulate_vsync_timeout;
static bool inject_stale_rrif_after_event_clear;
static bool ltdc_irq_priority_set;
static uint32_t ltdc_irq_priority;
static uint32_t ltdc_irq_subpriority;
static uint32_t ltdc_irq_clears;
static bool ltdc_irq_enabled;
static bool dma2d_clk_enabled;
static bool dma2d_irq_priority_set;
static uint32_t dma2d_irq_priority;
static uint32_t dma2d_irq_subpriority;
static uint32_t dma2d_irq_clears;
static bool dma2d_irq_enabled;
static bool dma2d_pending_xfer;
static bool dma2d_pending_blending;
static uint32_t dma2d_pending_src1;
static uint32_t dma2d_pending_src2;
static uint32_t dma2d_pending_dst;
static uint32_t dma2d_pending_w;
static uint32_t dma2d_pending_h;
static uint32_t dma2d_init_calls;
static uint32_t dma2d_start_it_calls;
static uint32_t dma2d_blend_it_calls;
static uint32_t dma2d_poll_calls;
static uint32_t dma2d_abort_calls;
static uint32_t dma2d_last_mode;
static bool simulate_dma2d_error;
static bool simulate_dma2d_timeout;
static bool simulate_dma2d_start_still_high_on_done;
static bool dma2d_timeout_observe_clear;
static uint32_t dma2d_cr_on_timeout;
static uint32_t dma2d_cr_on_clear_flag_after_timeout;
static uint32_t dma2d_cr_on_abort_entry;
static DMA2D_HandleTypeDef *dma2d_active_handle;
static uint32_t ltdc_set_addr_calls;
static uint32_t ltdc_last_addr;
static uint32_t ltdc_last_addr_layer;
static uint32_t ltdc_set_alpha_calls;
static uint32_t ltdc_last_alpha;
static uint32_t ltdc_last_alpha_layer;
static uint32_t ltdc_config_noreload_calls;
static uint32_t ltdc_last_noreload_layer;
static LTDC_LayerCfgTypeDef ltdc_last_noreload_cfg;
static uint32_t ltdc_reload_calls;
static uint32_t ltdc_last_reload_type;
static bool ltdc_pending_vsync_reload;
static uint32_t ltdc_rr_flag_clears;
static bool ltdc_rr_cleared_in_crit;
static uint32_t ltdc_stale_rrif_on_reload;
static bool pwr_clk_enabled;
static bool backup_access_enabled;
static bool bkpsram_clk_enabled;
static uint8_t test_qspi_journal[8192];
static uint8_t test_qspi_ota_dwl[DISPLAY_QSPI_OTA_DWL_BYTES];
static uint8_t test_qspi_ota_receipt[DISPLAY_QSPI_OTA_RECEIPT_BYTES];
static uint8_t qspi_cmd_log[64];
static size_t qspi_cmd_count;
static bool qspi_wel;
static uint32_t qspi_wip_polls_remaining;
static uint32_t qspi_sim_wip_polls;
static uint32_t qspi_poll_tick_step;
static uint32_t qspi_pending_addr;
static uint32_t qspi_pending_len;
static uint32_t qspi_pending_inst;
static uint32_t fail_qspi_cmd_at;
static bool fail_qspi_tx;
static bool fail_qspi_rx;
static uint32_t qspi_aborts;
static uint32_t qspi_mmap_enables;
static uint32_t qspi_last_indirect_sck_hz;
static uint32_t qspi_max_indirect_sck_hz;

_Static_assert(HAL_QSPI_STATE_READY == 0x01U && ((uint32_t)HAL_QSPI_STATE_READY & 0x2U) == 0U,
               "HAL_QSPI_STATE_READY must not carry busy bit 0x2");
_Static_assert(HAL_QSPI_STATE_ERROR == 0x04U && ((uint32_t)HAL_QSPI_STATE_ERROR & 0x2U) == 0U,
               "HAL_QSPI_STATE_ERROR must not carry busy bit 0x2");
_Static_assert(((uint32_t)HAL_QSPI_STATE_BUSY & 0x2U) != 0U &&
               ((uint32_t)HAL_QSPI_STATE_BUSY_INDIRECT_TX & 0x2U) != 0U &&
               ((uint32_t)HAL_QSPI_STATE_BUSY_INDIRECT_RX & 0x2U) != 0U &&
               ((uint32_t)HAL_QSPI_STATE_BUSY_MEM_MAPPED & 0x2U) != 0U,
               "Busy QSPI states must carry bit 0x2");

void test_display_pwr_clk_enable(void)
{
    pwr_clk_enabled = true;
}

void HAL_PWR_EnableBkUpAccess(void)
{
    assert(pwr_clk_enabled);
    backup_access_enabled = true;
}

void test_display_bkpsram_clk_enable(void)
{
    assert(backup_access_enabled);
    bkpsram_clk_enabled = true;
}

void test_display_ltdc_clear_flag(LTDC_HandleTypeDef *handle, uint32_t flag)
{
    assert(handle != NULL && handle->Instance == LTDC);
    handle->Instance->ICR = flag;
    handle->Instance->ISR &= ~flag;
    if ((flag & LTDC_FLAG_RR) != 0U) {
        ltdc_rr_flag_clears++;
        if (test_primask != 0U) {
            ltdc_rr_cleared_in_crit = true;
        }
    }
}

void test_display_ltdc_reload_immediate(LTDC_HandleTypeDef *handle)
{
    assert(handle != NULL && handle->Instance == LTDC);
    handle->Instance->SRCR |= LTDC_SRCR_IMR;
    handle->Instance->SRCR &= ~LTDC_SRCR_VBR;
    handle->Instance->ISR |= LTDC_ISR_RRIF;
    ltdc_pending_vsync_reload = false;
}

uint32_t test_display_read_cpsr(const LTDC_TypeDef *instance)
{
    assert(instance == LTDC);
    cpsr_reads++;
    return test_ltdc.CPSR;
}

static void cache_trace_push(CacheTraceKind kind, uintptr_t addr, int32_t size)
{
    if (cache_trace_count < sizeof cache_trace / sizeof cache_trace[0]) {
        cache_trace[cache_trace_count].kind = kind;
        cache_trace[cache_trace_count].addr = addr;
        cache_trace[cache_trace_count].size = size;
        cache_trace_count++;
    }
}

static uint16_t sim_pack_rgb565(uint8_t r8, uint8_t g8, uint8_t b8)
{
    return (uint16_t)((((uint16_t)r8 & 0xF8U) << 8U) |
                      (((uint16_t)g8 & 0xFCU) << 3U) |
                      ((uint16_t)b8 >> 3U));
}

static void sim_unpack_rgb565(uint16_t px, uint8_t *r8, uint8_t *g8, uint8_t *b8)
{
    uint32_t r5 = (px >> 11U) & 0x1FU;
    uint32_t g6 = (px >> 5U) & 0x3FU;
    uint32_t b5 = px & 0x1FU;
    *r8 = (uint8_t)((r5 << 3U) | (r5 >> 2U));
    *g8 = (uint8_t)((g6 << 2U) | (g6 >> 4U));
    *b8 = (uint8_t)((b5 << 3U) | (b5 >> 2U));
}

static uint16_t sim_blend_rgb888_over_rgb565(uint8_t fg_r, uint8_t fg_g, uint8_t fg_b,
                                             uint8_t alpha, uint16_t bg_px)
{
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint32_t inv_a;
    if (alpha == 0U) {
        return bg_px;
    }
    if (alpha >= 253U) {
        return sim_pack_rgb565(fg_r, fg_g, fg_b);
    }
    sim_unpack_rgb565(bg_px, &bg_r, &bg_g, &bg_b);
    inv_a = 255U - alpha;
    return sim_pack_rgb565(
        (uint8_t)(((uint32_t)fg_r * alpha + (uint32_t)bg_r * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_g * alpha + (uint32_t)bg_g * inv_a + 127U) / 255U),
        (uint8_t)(((uint32_t)fg_b * alpha + (uint32_t)bg_b * inv_a + 127U) / 255U));
}

static void sim_execute_dma2d_transfer(const DMA2D_HandleTypeDef *hdma2d,
                                       uint32_t src1, uint32_t src2, uint32_t dst_addr,
                                       uint32_t width, uint32_t height)
{
    uint16_t *dst = (uint16_t *)(uintptr_t)dst_addr;
    uint32_t dst_stride = width + hdma2d->Init.OutputOffset;
    uint32_t y;
    uint32_t x;
    assert(hdma2d->Init.ColorMode == DMA2D_OUTPUT_RGB565);
    if (hdma2d->Init.Mode == DMA2D_R2M) {
        uint8_t r8 = (uint8_t)((src1 >> 16U) & 0xFFU);
        uint8_t g8 = (uint8_t)((src1 >> 8U) & 0xFFU);
        uint8_t b8 = (uint8_t)(src1 & 0xFFU);
        uint16_t color16 = sim_pack_rgb565(r8, g8, b8);
        for (y = 0U; y < height; ++y) {
            uint16_t *row = dst + (size_t)y * dst_stride;
            for (x = 0U; x < width; ++x) {
                row[x] = color16;
            }
        }
    } else if (hdma2d->Init.Mode == DMA2D_M2M) {
        const uint16_t *src = (const uint16_t *)(uintptr_t)src1;
        uint32_t src_stride = width + hdma2d->LayerCfg[DMA2D_FOREGROUND_LAYER].InputOffset;
        assert(hdma2d->LayerCfg[DMA2D_FOREGROUND_LAYER].InputColorMode == DMA2D_INPUT_RGB565);
        for (y = 0U; y < height; ++y) {
            memcpy(dst + (size_t)y * dst_stride, src + (size_t)y * src_stride,
                   (size_t)width * sizeof(uint16_t));
        }
    } else if (hdma2d->Init.Mode == DMA2D_M2M_BLEND) {
        const DMA2D_LayerCfgTypeDef *fg = &hdma2d->LayerCfg[DMA2D_FOREGROUND_LAYER];
        const DMA2D_LayerCfgTypeDef *bg = &hdma2d->LayerCfg[DMA2D_BACKGROUND_LAYER];
        const uint16_t *bg_buf = (const uint16_t *)(uintptr_t)src2;
        uint32_t bg_stride = width + bg->InputOffset;
        assert(bg->InputColorMode == DMA2D_INPUT_RGB565);
        if (fg->InputColorMode == DMA2D_INPUT_A8) {
            uint8_t a = (uint8_t)((fg->InputAlpha >> 24U) & 0xFFU);
            uint8_t r8 = (uint8_t)((fg->InputAlpha >> 16U) & 0xFFU);
            uint8_t g8 = (uint8_t)((fg->InputAlpha >> 8U) & 0xFFU);
            uint8_t b8 = (uint8_t)(fg->InputAlpha & 0xFFU);
            assert(fg->AlphaMode == DMA2D_REPLACE_ALPHA);
            for (y = 0U; y < height; ++y) {
                uint16_t *dst_row = dst + (size_t)y * dst_stride;
                const uint16_t *bg_row = bg_buf + (size_t)y * bg_stride;
                for (x = 0U; x < width; ++x) {
                    dst_row[x] = sim_blend_rgb888_over_rgb565(r8, g8, b8, a, bg_row[x]);
                }
            }
        } else if (fg->InputColorMode == DMA2D_INPUT_RGB565) {
            const uint16_t *fg_buf = (const uint16_t *)(uintptr_t)src1;
            uint32_t fg_stride = width + fg->InputOffset;
            uint8_t a = (fg->AlphaMode == DMA2D_REPLACE_ALPHA) ? (uint8_t)fg->InputAlpha : 255U;
            for (y = 0U; y < height; ++y) {
                uint16_t *dst_row = dst + (size_t)y * dst_stride;
                const uint16_t *fg_row = fg_buf + (size_t)y * fg_stride;
                const uint16_t *bg_row = bg_buf + (size_t)y * bg_stride;
                for (x = 0U; x < width; ++x) {
                    uint8_t r8;
                    uint8_t g8;
                    uint8_t b8;
                    sim_unpack_rgb565(fg_row[x], &r8, &g8, &b8);
                    dst_row[x] = sim_blend_rgb888_over_rgb565(r8, g8, b8, a, bg_row[x]);
                }
            }
        } else if (fg->InputColorMode == DMA2D_INPUT_ARGB8888) {
            const uint32_t *fg_buf = (const uint32_t *)(uintptr_t)src1;
            uint32_t fg_stride = width + fg->InputOffset;
            for (y = 0U; y < height; ++y) {
                uint16_t *dst_row = dst + (size_t)y * dst_stride;
                const uint32_t *fg_row = fg_buf + (size_t)y * fg_stride;
                const uint16_t *bg_row = bg_buf + (size_t)y * bg_stride;
                for (x = 0U; x < width; ++x) {
                    uint32_t px = fg_row[x];
                    uint8_t pa = (uint8_t)((px >> 24U) & 0xFFU);
                    uint8_t r8 = (uint8_t)((px >> 16U) & 0xFFU);
                    uint8_t g8 = (uint8_t)((px >> 8U) & 0xFFU);
                    uint8_t b8 = (uint8_t)(px & 0xFFU);
                    uint8_t eff_a = (fg->AlphaMode == DMA2D_COMBINE_ALPHA)
                                        ? (uint8_t)(((uint32_t)pa * fg->InputAlpha + 127U) / 255U)
                                        : pa;
                    dst_row[x] = sim_blend_rgb888_over_rgb565(r8, g8, b8, eff_a, bg_row[x]);
                }
            }
        } else {
            assert(!"unsupported simulated FG color mode");
        }
    } else {
        assert(!"unsupported simulated DMA2D mode");
    }
}

void test_display_dma2d_clk_enable(void)
{
    dma2d_clk_enabled = true;
}

void test_display_dma2d_clear_flag(DMA2D_HandleTypeDef *handle, uint32_t flag)
{
    assert(handle != NULL && handle->Instance == DMA2D);
    if (dma2d_timeout_observe_clear) {
        assert(test_primask != 0U);
        dma2d_cr_on_clear_flag_after_timeout = handle->Instance->CR;
        dma2d_timeout_observe_clear = false;
    }
    handle->Instance->IFCR = flag;
    handle->Instance->ISR &= ~flag;
}

void SCB_CleanDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U && dsize > 0 && (dsize & 31) == 0);
    dcache_clean_calls++;
    dcache_clean_last_addr = (uintptr_t)addr;
    dcache_clean_last_size = dsize;
    cache_trace_push(CACHE_TRACE_CLEAN, (uintptr_t)addr, dsize);
}

void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U && dsize > 0 && (dsize & 31) == 0);
    dcache_inv_calls++;
    dcache_inv_last_addr = (uintptr_t)addr;
    dcache_inv_last_size = dsize;
    cache_trace_push(CACHE_TRACE_INV, (uintptr_t)addr, dsize);
}

void SCB_CleanInvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    assert(((uintptr_t)addr & 31U) == 0U && dsize > 0 && (dsize & 31) == 0);
    dcache_clean_inv_calls++;
}

OsResult os_mutex_init(OsMutex *mutex, OsMutexType type)
{
    assert(mutex != NULL && type == OS_MUTEX_NORMAL && test_ipsr == 0U);
    memset(mutex, 0, sizeof *mutex);
    mutex->type = type;
    os_mutex_inits++;
    return OS_SUCCESS;
}

OsResult os_mutex_lock(OsMutex *mutex, uint32_t timeout_ms)
{
    assert(mutex != NULL && test_ipsr == 0U && test_primask == 0U &&
           test_basepri == 0U && test_faultmask == 0U);
    assert(timeout_ms == OS_WAIT_FOREVER && mutex->depth == 0U);
    if (clear_ota_quiesced_on_mutex_lock) {
        clear_ota_quiesced_on_mutex_lock = false;
        test_primask = 1U;
        display_qspi_set_ota_quiesced(false);
        test_primask = 0U;
    }
    mutex->depth = 1U;
    os_mutex_locked = true;
    os_mutex_locks++;
    return OS_SUCCESS;
}

OsResult os_mutex_unlock(OsMutex *mutex)
{
    assert(mutex != NULL && test_ipsr == 0U && mutex->depth == 1U);
    mutex->depth = 0U;
    os_mutex_locked = false;
    os_mutex_unlocks++;
    return OS_SUCCESS;
}

OsResult os_event_init(OsEventFlags *events, uint32_t initial)
{
    assert(events != NULL && initial == 0U && test_ipsr == 0U);
    memset(events, 0, sizeof *events);
    os_event_inits++;
    return OS_SUCCESS;
}

OsResult os_event_clear(OsEventFlags *events, uint32_t bits)
{
    assert(events != NULL && bits != 0U && test_ipsr == 0U);
    events->bits &= ~bits;
    os_event_clears++;
    if ((bits & 1U) != 0U) {
        ltdc_rr_cleared_in_crit = false;
        if (inject_stale_rrif_after_event_clear) {
            test_ltdc.ISR |= LTDC_ISR_RRIF;
        }
    }
    return OS_SUCCESS;
}

OsResult os_event_set_from_isr(OsEventFlags *events, uint32_t bits)
{
    assert(events != NULL && bits != 0U && test_ipsr != 0U);
    events->bits |= bits;
    os_event_sets_from_isr++;
    if ((bits & 1U) != 0U) {
        vsync_event_sets_from_isr++;
    }
    if ((bits & 6U) != 0U) {
        dma2d_event_sets_from_isr++;
    }
    return OS_SUCCESS;
}

OsResult os_event_wait(OsEventFlags *events, uint32_t bits, OsEventMode mode,
                       bool clear_on_success, uint32_t timeout_ms, uint32_t *matched)
{
    assert(events != NULL && matched != NULL);
    assert(test_ipsr == 0U && test_primask == 0U && test_basepri == 0U && test_faultmask == 0U);
    assert(mode == OS_EVENT_ANY && clear_on_success && timeout_ms == 50U);
    os_event_waits++;
    if ((bits & 1U) != 0U) {
        vsync_event_waits++;
    }
    if ((bits & 6U) != 0U) {
        dma2d_event_waits++;
    }
    if ((events->bits & bits) != 0U) {
        os_event_early_wakeups++;
    }
    if ((bits & 1U) != 0U && (events->bits & bits) == 0U && ltdc_pending_vsync_reload) {
        ltdc_pending_vsync_reload = false;
        if (!simulate_vsync_timeout) {
            assert(ltdc_irq_enabled);
            test_ltdc.ISR |= LTDC_ISR_RRIF;
            test_ipsr = (uint32_t)LTDC_IRQn + 16U;
            display_ltdc_irq();
            test_ipsr = 0U;
        }
    }
    if ((bits & 6U) != 0U && (events->bits & bits) == 0U && dma2d_pending_xfer) {
        dma2d_pending_xfer = false;
        if (!simulate_dma2d_timeout) {
            assert(dma2d_irq_enabled && dma2d_active_handle != NULL);
            if (simulate_dma2d_error) {
                test_dma2d.CR &= ~DMA2D_CR_START;
                test_dma2d.ISR |= DMA2D_FLAG_TE;
            } else {
                sim_execute_dma2d_transfer(dma2d_active_handle, dma2d_pending_src1,
                                           dma2d_pending_src2, dma2d_pending_dst,
                                           dma2d_pending_w, dma2d_pending_h);
                test_dma2d.CR &= ~DMA2D_CR_START;
                test_dma2d.ISR |= DMA2D_FLAG_TC;
            }
            test_ipsr = (uint32_t)DMA2D_IRQn + 16U;
            display_dma2d_irq();
            test_ipsr = 0U;
            if (!simulate_dma2d_error && simulate_dma2d_start_still_high_on_done) {
                test_dma2d.CR |= DMA2D_CR_START;
            }
        } else {
            dma2d_cr_on_timeout = test_dma2d.CR;
            dma2d_timeout_observe_clear = true;
        }
    }
    *matched = events->bits & bits;
    if (*matched == 0U) {
        return OS_TIMEOUT;
    }
    events->bits &= ~*matched;
    return OS_SUCCESS;
}
static MPU_Region_InitTypeDef regions[8];
static bool mpu_enabled;
static bool mpu_disabled_while_dcache_active;
static bool dma_region_dropped;
static bool region5_before_region4;
static bool sdram_ready;
static bool qspi_ready;
static bool external_bus_stalled;
static uint8_t qspi_result = QSPI_OK;
static HAL_StatusTypeDef sdram_result = HAL_OK;
static uint32_t commands;
static uint32_t ticks;
static uint32_t touch_startup_ms;
static uint32_t touch_ready_at;
static uint32_t identity_reads;
static uint32_t touch_reads;
static uint32_t polling_writes;
static uint8_t touch_identity = 0x51U;
static bool first_identity_unstable;
static bool splash_present_before_backlight;
static GPIO_PinState backlight_pin_state;
static uint32_t backlight_pin_writes;

static const MPU_Region_InitTypeDef *region_at(uint32_t address)
{
    const MPU_Region_InitTypeDef *found = NULL;
    size_t index;
    if (!mpu_enabled) {
        return NULL;
    }
    for (index = 0; index < sizeof regions / sizeof regions[0]; ++index) {
        const MPU_Region_InitTypeDef *region = &regions[index];
        uint64_t bytes = UINT64_C(1) << (region->Size + 1U);
        if (region->Enable == MPU_REGION_ENABLE && address >= region->BaseAddress &&
            (uint64_t)address - region->BaseAddress < bytes) {
            found = region;
        }
    }
    return found;
}

static bool normal_read(uint32_t address)
{
    const MPU_Region_InitTypeDef *region = region_at(address);
    if (region != NULL) {
        return region->AccessPermission != MPU_REGION_NO_ACCESS &&
               (region->TypeExtField == MPU_TEX_LEVEL1 ||
                region->IsCacheable == MPU_ACCESS_CACHEABLE);
    }
    return address >= 0x60000000U && address < 0xA0000000U;
}

static bool dma_region_protected(void)
{
    const MPU_Region_InitTypeDef *region = region_at(0x2004C000U);
    return region != NULL &&
           region->Number == MPU_REGION_NUMBER3 &&
           region->BaseAddress == 0x2004C000U &&
           region->Size == MPU_REGION_SIZE_16KB &&
           region->SubRegionDisable == 0U &&
           region->AccessPermission == MPU_REGION_FULL_ACCESS &&
           region->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE &&
           region->TypeExtField == MPU_TEX_LEVEL1 &&
           region->IsCacheable == MPU_ACCESS_NOT_CACHEABLE &&
           region->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE &&
           region->IsShareable == MPU_ACCESS_SHAREABLE &&
           region_at(0x20050000U) == NULL;
}

static void speculative_read(uint32_t address)
{
    if (normal_read(address) &&
        ((!sdram_ready && address == 0xC0000000U) ||
         (!qspi_ready && address >= 0x90000000U && address < 0xA0000000U) ||
         (address >= 0x60000000U && address < 0x80000000U &&
          (test_fmc_bank1.BTCR[0] & FMC_BCR1_MBKEN) != 0U))) {
        external_bus_stalled = true;
    }
}

void HAL_MPU_Disable(void)
{
    if ((test_core.CCR & SCB_CCR_DC_Msk) != 0U && mpu_enabled) {
        mpu_disabled_while_dcache_active = true;
    }
    mpu_enabled = false;
}

void HAL_MPU_ConfigRegion(MPU_Region_InitTypeDef *region)
{
    bool had_dma = mpu_enabled && dma_region_protected();
    assert(region->Number < sizeof regions / sizeof regions[0]);
    assert(IS_MPU_REGION_SIZE(region->Size));
    if (region->Number == MPU_REGION_NUMBER4 && region->Enable == MPU_REGION_ENABLE) {
        region5_before_region4 = sdram_ready &&
                                 regions[MPU_REGION_NUMBER5].Enable == MPU_REGION_ENABLE;
    }
    regions[region->Number] = *region;
    if (mpu_enabled && region->Number == MPU_REGION_NUMBER6 && region->Enable == MPU_REGION_ENABLE) {
        speculative_read(0x90000000U);
    }
    if (had_dma && !dma_region_protected()) {
        dma_region_dropped = true;
    }
}

void HAL_MPU_Enable(uint32_t control)
{
    assert(control == MPU_PRIVILEGED_DEFAULT);
    mpu_enabled = true;
    speculative_read(0xC0000000U);
    speculative_read(0x90000000U);
}

bool control_bus_init(void)
{
    return true;
}

bool control_bus_read(uint16_t address, uint16_t reg, ControlBusRegister width,
                      uint8_t *data, uint16_t count)
{
    assert(address == 0x70U && width == CONTROL_BUS_REG8);
    if (reg == 0xA8U) {
        assert(count == 1U);
        identity_reads++;
        *data = ticks < touch_ready_at || (first_identity_unstable && identity_reads == 1U) ?
                0U : touch_identity;
    } else {
        static const uint8_t touch[14] = {
            DISPLAY_GESTURE_MOVE_RIGHT, 0x01U,
            0x80U, 32U, 0x00U, 48U, 25U, 0x00U,
            0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
        };
        assert(reg == 0x01U && count == sizeof touch);
        touch_reads++;
        memcpy(data, touch, sizeof touch);
    }
    return !external_bus_stalled;
}

bool control_bus_write(uint16_t address, uint16_t reg, ControlBusRegister width,
                       uint8_t *data, uint16_t count)
{
    assert(address == 0x70U && reg == 0xA4U && width == CONTROL_BUS_REG8 &&
           count == 1U && *data == 0U);
    polling_writes++;
    return !external_bus_stalled;
}

void BSP_SDRAM_MspInit(SDRAM_HandleTypeDef *handle, void *context)
{
    assert(handle->Instance == FMC_SDRAM_DEVICE && context == NULL);
}

void HAL_NVIC_SetPriority(IRQn_Type irq, uint32_t priority, uint32_t subpriority)
{
    if (irq == LTDC_IRQn) {
        assert(priority == 8U && subpriority == 0U);
        ltdc_irq_priority_set = true;
        ltdc_irq_priority = priority;
        ltdc_irq_subpriority = subpriority;
    } else if (irq == DMA2D_IRQn) {
        assert(priority == 7U && subpriority == 0U);
        dma2d_irq_priority_set = true;
        dma2d_irq_priority = priority;
        dma2d_irq_subpriority = subpriority;
    } else {
        assert(!"unexpected HAL_NVIC_SetPriority IRQ");
    }
}

void HAL_NVIC_ClearPendingIRQ(IRQn_Type irq)
{
    if (irq == LTDC_IRQn) {
        ltdc_irq_clears++;
    } else if (irq == DMA2D_IRQn) {
        dma2d_irq_clears++;
    } else {
        assert(!"unexpected HAL_NVIC_ClearPendingIRQ IRQ");
    }
}

void HAL_NVIC_EnableIRQ(IRQn_Type irq)
{
    assert(test_primask != 0U);
    if (irq == LTDC_IRQn) {
        ltdc_irq_enabled = true;
    } else if (irq == DMA2D_IRQn) {
        dma2d_irq_enabled = true;
    } else {
        assert(!"unexpected HAL_NVIC_EnableIRQ IRQ");
    }
}

void HAL_NVIC_DisableIRQ(IRQn_Type irq)
{
    if (irq == LTDC_IRQn) {
        ltdc_irq_enabled = false;
        return;
    }
    if (irq == DMA2D_IRQn) {
        dma2d_irq_enabled = false;
        return;
    }
    assert(irq == SDRAM_DMAx_IRQn);
}

HAL_StatusTypeDef HAL_SDRAM_Init(SDRAM_HandleTypeDef *handle, FMC_SDRAM_TimingTypeDef *timing)
{
    assert(handle->Instance == FMC_SDRAM_DEVICE && timing->RCDDelay != 0U);
    speculative_read(0x60000000U);
    return external_bus_stalled ? HAL_TIMEOUT : sdram_result;
}

HAL_StatusTypeDef HAL_SDRAM_SendCommand(SDRAM_HandleTypeDef *handle,
                                      FMC_SDRAM_CommandTypeDef *command, uint32_t timeout)
{
    (void)handle;
    assert(command->CommandTarget == FMC_SDRAM_CMD_TARGET_BANK1 && timeout == 100U);
    commands++;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_SDRAM_ProgramRefreshRate(SDRAM_HandleTypeDef *handle, uint32_t refresh)
{
    (void)handle;
    assert(commands == 4U && refresh != 0U);
    sdram_ready = !external_bus_stalled;
    return sdram_ready ? HAL_OK : HAL_TIMEOUT;
}

void HAL_Delay(uint32_t milliseconds)
{
    assert(milliseconds != 0U);
    ticks += milliseconds;
}

uint32_t HAL_GetTick(void)
{
    return ticks;
}

uint32_t HAL_RCC_GetHCLKFreq(void)
{
    return 216000000U;
}

void HAL_RCCEx_GetPeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    memset(clocks, 0, sizeof *clocks);
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *clocks)
{
    assert(clocks->PeriphClockSelection == RCC_PERIPHCLK_LTDC);
    return HAL_OK;
}

void HAL_GPIO_Init(GPIO_TypeDef *port, GPIO_InitTypeDef *pins)
{
    (void)port;
    assert(pins->Pin != 0U);
}

void HAL_GPIO_WritePin(GPIO_TypeDef *port, uint16_t pins, GPIO_PinState state)
{
    assert(pins != 0U);
    if (port == GPIOI && pins == GPIO_PIN_12) {
        const uint16_t *fb = (const uint16_t *)0xC0000000U;
        assert(state == GPIO_PIN_SET);
        touch_ready_at = ticks + touch_startup_ms;
        splash_present_before_backlight =
            fb[0] != 0U &&
            fb[(DISPLAY_HEIGHT - 1U - 86U) * DISPLAY_WIDTH + (DISPLAY_WIDTH - 1U - 248U)] != fb[0] &&
            fb[(DISPLAY_HEIGHT - 1U - 206U) * DISPLAY_WIDTH + (DISPLAY_WIDTH - 1U - 240U)] != fb[0] &&
            fb[(DISPLAY_HEIGHT - 1U - 206U) * DISPLAY_WIDTH + (DISPLAY_WIDTH - 1U - 148U)] !=
            fb[(DISPLAY_HEIGHT - 1U - 206U) * DISPLAY_WIDTH + (DISPLAY_WIDTH - 1U - 331U)];
    } else if (port == GPIOK && pins == GPIO_PIN_3) {
        assert(state == GPIO_PIN_SET || state == GPIO_PIN_RESET);
        backlight_pin_state = state;
        backlight_pin_writes++;
    } else {
        assert(!"unexpected HAL_GPIO_WritePin pin");
    }
}

HAL_StatusTypeDef HAL_LTDC_Init(LTDC_HandleTypeDef *handle)
{
    assert(handle->Instance == LTDC && sdram_ready);
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_ConfigLayer(LTDC_HandleTypeDef *handle,
                                     LTDC_LayerCfgTypeDef *layer, uint32_t index)
{
    assert(handle != NULL && handle->Instance == LTDC && layer != NULL);
    assert(layer->FBStartAdress == DISPLAY_FB0_ADDR && index == 0U);
    handle->LayerCfg[index] = *layer;
    test_ltdc_layer[index].CR |= LTDC_LxCR_LEN;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_ConfigLayer_NoReload(LTDC_HandleTypeDef *handle,
                                                LTDC_LayerCfgTypeDef *layer, uint32_t index)
{
    assert(handle != NULL && handle->Instance == LTDC && layer != NULL && index < 2U);
    assert((handle->Instance->SRCR & LTDC_SRCR_VBR) == 0U);
    assert((handle->Instance->IER & LTDC_IER_RRIE) == 0U);
    assert(handle->Lock == HAL_UNLOCKED);
    handle->LayerCfg[index] = *layer;
    test_ltdc_layer[index].CR |= LTDC_LxCR_LEN;
    ltdc_config_noreload_calls++;
    ltdc_last_noreload_layer = index;
    ltdc_last_noreload_cfg = *layer;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_SetAddress_NoReload(LTDC_HandleTypeDef *handle,
                                               uint32_t address, uint32_t index)
{
    assert(handle != NULL && handle->Instance == LTDC && index < 2U);
    assert((handle->Instance->SRCR & LTDC_SRCR_VBR) == 0U);
    assert((handle->Instance->IER & LTDC_IER_RRIE) == 0U);
    assert(handle->Lock == HAL_UNLOCKED);
    handle->LayerCfg[index].FBStartAdress = address;
    ltdc_set_addr_calls++;
    ltdc_last_addr = address;
    ltdc_last_addr_layer = index;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_SetAlpha_NoReload(LTDC_HandleTypeDef *handle,
                                             uint32_t alpha, uint32_t index)
{
    assert(handle != NULL && handle->Instance == LTDC && index < 2U && alpha <= 255U);
    assert((handle->Instance->SRCR & LTDC_SRCR_VBR) == 0U);
    assert((handle->Instance->IER & LTDC_IER_RRIE) == 0U);
    assert(handle->Lock == HAL_UNLOCKED);
    handle->LayerCfg[index].Alpha = alpha;
    ltdc_set_alpha_calls++;
    ltdc_last_alpha = alpha;
    ltdc_last_alpha_layer = index;
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

HAL_StatusTypeDef HAL_LTDC_Reload(LTDC_HandleTypeDef *handle, uint32_t reload_type)
{
    assert(handle != NULL && handle->Instance == LTDC && IS_LTDC_RELOAD(reload_type));
    assert(handle->Lock == HAL_UNLOCKED);
    ltdc_reload_calls++;
    ltdc_last_reload_type = reload_type;
    if (reload_type == LTDC_RELOAD_VERTICAL_BLANKING) {
        assert(test_primask != 0U);
        assert(ltdc_rr_cleared_in_crit);
        ltdc_rr_cleared_in_crit = false;
        if ((handle->Instance->ISR & LTDC_ISR_RRIF) != 0U) {
            ltdc_stale_rrif_on_reload++;
        }
        __HAL_LTDC_ENABLE_IT(handle, LTDC_IT_RR);
        handle->Instance->SRCR = reload_type;
        ltdc_pending_vsync_reload = true;
        if ((handle->Instance->ISR & LTDC_ISR_RRIF) != 0U && ltdc_irq_enabled) {
            uint32_t saved_ipsr = test_ipsr;
            test_ipsr = (uint32_t)LTDC_IRQn + 16U;
            display_ltdc_irq();
            test_ipsr = saved_ipsr;
        }
    } else {
        __HAL_LTDC_ENABLE_IT(handle, LTDC_IT_RR);
        handle->Instance->SRCR = 0U;
        handle->Instance->ISR |= LTDC_ISR_RRIF;
    }
    return external_bus_stalled ? HAL_TIMEOUT : HAL_OK;
}

void HAL_LTDC_IRQHandler(LTDC_HandleTypeDef *handle)
{
    assert(handle != NULL && handle->Instance == LTDC && test_ipsr != 0U);
    if (((handle->Instance->ISR & LTDC_ISR_RRIF) != 0U) &&
        ((handle->Instance->IER & LTDC_IER_RRIE) != 0U)) {
        __HAL_LTDC_DISABLE_IT(handle, LTDC_IT_RR);
        __HAL_LTDC_CLEAR_FLAG(handle, LTDC_FLAG_RR);
        handle->Instance->SRCR &= ~LTDC_SRCR_VBR;
        handle->State = HAL_LTDC_STATE_READY;
        handle->Lock = HAL_UNLOCKED;
        HAL_LTDC_ReloadEventCallback(handle);
    }
}

HAL_StatusTypeDef HAL_DMA2D_Init(DMA2D_HandleTypeDef *hdma2d)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && dma2d_clk_enabled);
    dma2d_init_calls++;
    dma2d_last_mode = hdma2d->Init.Mode;
    dma2d_active_handle = hdma2d;
    MODIFY_REG(hdma2d->Instance->CR, DMA2D_CR_MODE, hdma2d->Init.Mode);
    MODIFY_REG(hdma2d->Instance->OPFCCR, DMA2D_OPFCCR_CM, hdma2d->Init.ColorMode);
    MODIFY_REG(hdma2d->Instance->OOR, DMA2D_OOR_LO, hdma2d->Init.OutputOffset);
    hdma2d->ErrorCode = HAL_DMA2D_ERROR_NONE;
    hdma2d->State = HAL_DMA2D_STATE_READY;
    hdma2d->Lock = HAL_UNLOCKED;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_ConfigLayer(DMA2D_HandleTypeDef *hdma2d, uint32_t layer_idx)
{
    const DMA2D_LayerCfgTypeDef *cfg;
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && layer_idx < MAX_DMA2D_LAYER);
    cfg = &hdma2d->LayerCfg[layer_idx];
    if (layer_idx == DMA2D_BACKGROUND_LAYER) {
        hdma2d->Instance->BGOR = cfg->InputOffset;
        hdma2d->Instance->BGPFCCR = cfg->InputColorMode | (cfg->AlphaMode << DMA2D_BGPFCCR_AM_Pos) |
                                    ((cfg->InputColorMode == DMA2D_INPUT_A8 || cfg->InputColorMode == DMA2D_INPUT_A4)
                                         ? (cfg->InputAlpha & DMA2D_BGPFCCR_ALPHA)
                                         : (cfg->InputAlpha << DMA2D_BGPFCCR_ALPHA_Pos));
    } else {
        hdma2d->Instance->FGOR = cfg->InputOffset;
        hdma2d->Instance->FGPFCCR = cfg->InputColorMode | (cfg->AlphaMode << DMA2D_FGPFCCR_AM_Pos) |
                                    ((cfg->InputColorMode == DMA2D_INPUT_A8 || cfg->InputColorMode == DMA2D_INPUT_A4)
                                         ? (cfg->InputAlpha & DMA2D_FGPFCCR_ALPHA)
                                         : (cfg->InputAlpha << DMA2D_FGPFCCR_ALPHA_Pos));
        if (cfg->InputColorMode == DMA2D_INPUT_A8 || cfg->InputColorMode == DMA2D_INPUT_A4) {
            hdma2d->Instance->FGCOLR = cfg->InputAlpha & 0x00FFFFFFU;
        }
    }
    hdma2d->State = HAL_DMA2D_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_Start(DMA2D_HandleTypeDef *hdma2d, uint32_t pdata,
                                  uint32_t dst_address, uint32_t width, uint32_t height)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && width > 0U && height > 0U);
    dma2d_active_handle = hdma2d;
    cache_trace_push(CACHE_TRACE_DMA2D_START, (uintptr_t)dst_address, (int32_t)(width * height));
    hdma2d->State = HAL_DMA2D_STATE_BUSY;
    hdma2d->Instance->OMAR = dst_address;
    hdma2d->Instance->CR |= DMA2D_CR_START;
    if (simulate_dma2d_error) {
        hdma2d->Instance->ISR |= DMA2D_FLAG_TE;
    } else if (!simulate_dma2d_timeout) {
        sim_execute_dma2d_transfer(hdma2d, pdata, 0U, dst_address, width, height);
        hdma2d->Instance->ISR |= DMA2D_FLAG_TC;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_BlendingStart(DMA2D_HandleTypeDef *hdma2d, uint32_t src1,
                                          uint32_t src2, uint32_t dst_address,
                                          uint32_t width, uint32_t height)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && width > 0U && height > 0U);
    dma2d_active_handle = hdma2d;
    cache_trace_push(CACHE_TRACE_DMA2D_START, (uintptr_t)dst_address, (int32_t)(width * height));
    hdma2d->State = HAL_DMA2D_STATE_BUSY;
    hdma2d->Instance->BGMAR = src2;
    hdma2d->Instance->OMAR = dst_address;
    hdma2d->Instance->CR |= DMA2D_CR_START;
    if (simulate_dma2d_error) {
        hdma2d->Instance->ISR |= DMA2D_FLAG_TE;
    } else if (!simulate_dma2d_timeout) {
        sim_execute_dma2d_transfer(hdma2d, src1, src2, dst_address, width, height);
        hdma2d->Instance->ISR |= DMA2D_FLAG_TC;
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_Start_IT(DMA2D_HandleTypeDef *hdma2d, uint32_t pdata,
                                     uint32_t dst_address, uint32_t width, uint32_t height)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && width > 0U && height > 0U);
    assert(test_primask != 0U);
    dma2d_start_it_calls++;
    dma2d_active_handle = hdma2d;
    dma2d_pending_xfer = true;
    dma2d_pending_blending = false;
    dma2d_pending_src1 = pdata;
    dma2d_pending_src2 = 0U;
    dma2d_pending_dst = dst_address;
    dma2d_pending_w = width;
    dma2d_pending_h = height;
    cache_trace_push(CACHE_TRACE_DMA2D_START, (uintptr_t)dst_address, (int32_t)(width * height));
    hdma2d->State = HAL_DMA2D_STATE_BUSY;
    hdma2d->Instance->OMAR = dst_address;
    __HAL_DMA2D_ENABLE_IT(hdma2d, DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE);
    hdma2d->Instance->CR |= DMA2D_CR_START;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_BlendingStart_IT(DMA2D_HandleTypeDef *hdma2d, uint32_t src1,
                                             uint32_t src2, uint32_t dst_address,
                                             uint32_t width, uint32_t height)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && width > 0U && height > 0U);
    assert(test_primask != 0U);
    dma2d_blend_it_calls++;
    dma2d_active_handle = hdma2d;
    dma2d_pending_xfer = true;
    dma2d_pending_blending = true;
    dma2d_pending_src1 = src1;
    dma2d_pending_src2 = src2;
    dma2d_pending_dst = dst_address;
    dma2d_pending_w = width;
    dma2d_pending_h = height;
    cache_trace_push(CACHE_TRACE_DMA2D_START, (uintptr_t)dst_address, (int32_t)(width * height));
    hdma2d->State = HAL_DMA2D_STATE_BUSY;
    hdma2d->Instance->BGMAR = src2;
    hdma2d->Instance->OMAR = dst_address;
    __HAL_DMA2D_ENABLE_IT(hdma2d, DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE);
    hdma2d->Instance->CR |= DMA2D_CR_START;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_PollForTransfer(DMA2D_HandleTypeDef *hdma2d, uint32_t timeout)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && timeout == 50U);
    dma2d_poll_calls++;
    if ((hdma2d->Instance->ISR & (DMA2D_FLAG_TE | DMA2D_FLAG_CE)) != 0U) {
        __HAL_DMA2D_CLEAR_FLAG(hdma2d, DMA2D_FLAG_TE | DMA2D_FLAG_CE);
        hdma2d->State = HAL_DMA2D_STATE_ERROR;
        hdma2d->Lock = HAL_UNLOCKED;
        return HAL_ERROR;
    }
    if ((hdma2d->Instance->ISR & DMA2D_FLAG_TC) == 0U) {
        hdma2d->State = HAL_DMA2D_STATE_TIMEOUT;
        hdma2d->Lock = HAL_UNLOCKED;
        return HAL_TIMEOUT;
    }
    __HAL_DMA2D_CLEAR_FLAG(hdma2d, DMA2D_FLAG_TC);
    hdma2d->Instance->CR &= ~DMA2D_CR_START;
    hdma2d->State = HAL_DMA2D_STATE_READY;
    hdma2d->Lock = HAL_UNLOCKED;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_DMA2D_Abort(DMA2D_HandleTypeDef *hdma2d)
{
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D);
    dma2d_cr_on_abort_entry = hdma2d->Instance->CR;
    dma2d_abort_calls++;
    dma2d_pending_xfer = false;
    hdma2d->Instance->CR &= ~(DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE);
    hdma2d->State = HAL_DMA2D_STATE_READY;
    hdma2d->Lock = HAL_UNLOCKED;
    return HAL_OK;
}

void HAL_DMA2D_IRQHandler(DMA2D_HandleTypeDef *hdma2d)
{
    uint32_t isr;
    uint32_t cr;
    assert(hdma2d != NULL && hdma2d->Instance == DMA2D && test_ipsr != 0U);
    isr = hdma2d->Instance->ISR;
    cr = hdma2d->Instance->CR;
    if ((isr & DMA2D_FLAG_TE) != 0U && (cr & DMA2D_IT_TE) != 0U) {
        __HAL_DMA2D_DISABLE_IT(hdma2d, DMA2D_IT_TE);
        __HAL_DMA2D_CLEAR_FLAG(hdma2d, DMA2D_FLAG_TE);
        hdma2d->ErrorCode |= HAL_DMA2D_ERROR_TE;
        hdma2d->State = HAL_DMA2D_STATE_ERROR;
        hdma2d->Lock = HAL_UNLOCKED;
        if (hdma2d->XferErrorCallback != NULL) {
            hdma2d->XferErrorCallback(hdma2d);
        }
    }
    if ((isr & DMA2D_FLAG_CE) != 0U && (cr & DMA2D_IT_CE) != 0U) {
        __HAL_DMA2D_DISABLE_IT(hdma2d, DMA2D_IT_CE);
        __HAL_DMA2D_CLEAR_FLAG(hdma2d, DMA2D_FLAG_CE);
        hdma2d->ErrorCode |= HAL_DMA2D_ERROR_CE;
        hdma2d->State = HAL_DMA2D_STATE_ERROR;
        hdma2d->Lock = HAL_UNLOCKED;
        if (hdma2d->XferErrorCallback != NULL) {
            hdma2d->XferErrorCallback(hdma2d);
        }
    }
    if ((isr & DMA2D_FLAG_TC) != 0U && (cr & DMA2D_IT_TC) != 0U) {
        __HAL_DMA2D_DISABLE_IT(hdma2d, DMA2D_IT_TC);
        __HAL_DMA2D_CLEAR_FLAG(hdma2d, DMA2D_FLAG_TC);
        hdma2d->State = HAL_DMA2D_STATE_READY;
        hdma2d->Lock = HAL_UNLOCKED;
        if (hdma2d->XferCpltCallback != NULL) {
            hdma2d->XferCpltCallback(hdma2d);
        }
    }
}

static void record_indirect_clock(const QSPI_HandleTypeDef *hqspi)
{
    uint32_t prescaler = (hqspi->Instance->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos;
    uint32_t sck_hz = HAL_RCC_GetHCLKFreq() / (prescaler + 1U);
    assert(sck_hz <= 50000000U);
    assert(prescaler == 5U);
    qspi_last_indirect_sck_hz = sck_hz;
    if (sck_hz > qspi_max_indirect_sck_hz) {
        qspi_max_indirect_sck_hz = sck_hz;
    }
}

uint8_t BSP_QSPI_Init(void)
{
    QSPIHandle.Instance = QUADSPI;
    QSPIHandle.Init.ClockPrescaler = 1U;
    QSPIHandle.State = HAL_QSPI_STATE_READY;
    QSPIHandle.Lock = HAL_UNLOCKED;
    QUADSPI->SR = 0U;
    QUADSPI->CCR = 0U;
    MODIFY_REG(QUADSPI->CR, QUADSPI_CR_PRESCALER,
               ((QSPIHandle.Init.ClockPrescaler & 0xFFU) << QUADSPI_CR_PRESCALER_Pos));
    return qspi_result;
}

uint8_t BSP_QSPI_EnableMemoryMappedMode(void)
{
    assert(qspi_result == QSPI_OK);
    assert(QSPIHandle.Instance == QUADSPI);
    if (QSPIHandle.State != HAL_QSPI_STATE_READY) {
        return QSPI_ERROR;
    }
    if (__HAL_QSPI_GET_FLAG(&QSPIHandle, QSPI_FLAG_BUSY) != RESET) {
        QSPIHandle.State = HAL_QSPI_STATE_ERROR;
        return QSPI_ERROR;
    }
    assert((QUADSPI->CCR & QUADSPI_CCR_FMODE) == 0U);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    MODIFY_REG(QSPIHandle.Instance->CCR, QUADSPI_CCR_FMODE, QUADSPI_CCR_FMODE);
    SET_BIT(QSPIHandle.Instance->SR, QUADSPI_SR_BUSY);
    QSPIHandle.State = HAL_QSPI_STATE_BUSY_MEM_MAPPED;
    qspi_ready = true;
    qspi_mmap_enables++;
    return QSPI_OK;
}

HAL_StatusTypeDef HAL_QSPI_Abort(QSPI_HandleTypeDef *hqspi)
{
    assert(hqspi == &QSPIHandle && hqspi->Instance == QUADSPI);
    /* MPU_REGION_NUMBER6 MUST be disabled before exiting Memory-Mapped Mode. */
    assert(!normal_read(0x90000000U));
    if ((hqspi->Instance->SR & QUADSPI_SR_BUSY) != 0U) {
        uint32_t prescaler = (hqspi->Instance->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos;
        /* RM0385: QUADSPI_CR.PRESCALER can only be modified while BUSY == 0. */
        if (qspi_ready) {
            assert(prescaler == (hqspi->Init.ClockPrescaler & 0xFFU));
        } else {
            assert(prescaler == 5U);
        }
    }
    qspi_aborts++;
    /* Mirror stm32f7xx_hal_qspi.c:2264: only abort hardware when (State & 0x2U) != 0U. */
    if (((uint32_t)hqspi->State & 0x2U) != 0U) {
        hqspi->Lock = HAL_UNLOCKED;
        qspi_ready = false;
        speculative_read(0x90000000U);
        if ((hqspi->Instance->SR & QUADSPI_SR_BUSY) != 0U) {
            CLEAR_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
            CLEAR_BIT(hqspi->Instance->CCR, QUADSPI_CCR_FMODE);
        }
        hqspi->State = HAL_QSPI_STATE_READY;
    }
    return HAL_OK;
}

static uint8_t *qspi_test_buffer(uint32_t addr, uint32_t len, bool *is_ota)
{
    assert(len != 0U);
    if (addr >= DISPLAY_QSPI_JOURNAL_BASE &&
        addr < DISPLAY_QSPI_JOURNAL_BASE + DISPLAY_QSPI_JOURNAL_BYTES &&
        len <= (DISPLAY_QSPI_JOURNAL_BASE + DISPLAY_QSPI_JOURNAL_BYTES) - addr) {
        if (is_ota != NULL) {
            *is_ota = false;
        }
        return test_qspi_journal + (addr - DISPLAY_QSPI_JOURNAL_BASE);
    }
    if (addr >= DISPLAY_QSPI_OTA_DWL_BASE &&
        addr < DISPLAY_QSPI_OTA_DWL_BASE + DISPLAY_QSPI_OTA_DWL_BYTES &&
        len <= (DISPLAY_QSPI_OTA_DWL_BASE + DISPLAY_QSPI_OTA_DWL_BYTES) - addr) {
        if (is_ota != NULL) {
            *is_ota = true;
        }
        return test_qspi_ota_dwl + (addr - DISPLAY_QSPI_OTA_DWL_BASE);
    }
    if (addr >= DISPLAY_QSPI_OTA_RECEIPT_BASE &&
        addr < DISPLAY_QSPI_OTA_RECEIPT_BASE + DISPLAY_QSPI_OTA_RECEIPT_BYTES &&
        len <= (DISPLAY_QSPI_OTA_RECEIPT_BASE + DISPLAY_QSPI_OTA_RECEIPT_BYTES) - addr) {
        if (is_ota != NULL) {
            *is_ota = true;
        }
        return test_qspi_ota_receipt + (addr - DISPLAY_QSPI_OTA_RECEIPT_BASE);
    }
    assert(false);
    return NULL;
}

HAL_StatusTypeDef HAL_QSPI_Command(QSPI_HandleTypeDef *hqspi, QSPI_CommandTypeDef *cmd, uint32_t timeout)
{
    assert(hqspi == &QSPIHandle && cmd != NULL && timeout != 0U);
    assert(!normal_read(0x90000000U) && !qspi_ready);
    assert((hqspi->Instance->CCR & QUADSPI_CCR_FMODE) != QUADSPI_CCR_FMODE);
    assert((hqspi->Instance->SR & QUADSPI_SR_BUSY) == 0U);
    assert(hqspi->State == HAL_QSPI_STATE_READY);
    record_indirect_clock(hqspi);
    assert(cmd->InstructionMode == QSPI_INSTRUCTION_1_LINE);
    assert(cmd->AlternateByteMode == QSPI_ALTERNATE_BYTES_NONE);
    assert(cmd->DummyCycles == 0U);
    assert(cmd->DdrMode == QSPI_DDR_MODE_DISABLE);
    assert(cmd->SIOOMode == QSPI_SIOO_INST_EVERY_CMD);

    CLEAR_BIT(hqspi->Instance->CCR, QUADSPI_CCR_FMODE);
    if (qspi_cmd_count < sizeof qspi_cmd_log) {
        qspi_cmd_log[qspi_cmd_count] = (uint8_t)cmd->Instruction;
    }
    qspi_cmd_count++;
    if (fail_qspi_cmd_at != 0U && qspi_cmd_count == fail_qspi_cmd_at) {
        SET_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
        hqspi->State = HAL_QSPI_STATE_ERROR;
        return HAL_ERROR;
    }

    qspi_pending_inst = cmd->Instruction;
    if (cmd->Instruction == 0x06U) {
        assert(cmd->AddressMode == QSPI_ADDRESS_NONE && cmd->DataMode == QSPI_DATA_NONE);
        qspi_wel = true;
        hqspi->State = HAL_QSPI_STATE_READY;
    } else if (cmd->Instruction == 0x20U) {
        bool is_ota = false;
        uint8_t *buf;
        assert(qspi_wel);
        assert(cmd->AddressMode == QSPI_ADDRESS_1_LINE && cmd->AddressSize == QSPI_ADDRESS_24_BITS);
        assert(cmd->DataMode == QSPI_DATA_NONE);
        assert((cmd->Address & 0xFFFU) == 0U);
        buf = qspi_test_buffer(cmd->Address, 4096U, &is_ota);
        if (is_ota) {
            assert(display_qspi_ota_quiesced());
        }
        if (os_mutex_inits > 0U) {
            assert(os_mutex_locked);
        }
        memset(buf, 0xFF, 4096U);
        qspi_wel = false;
        qspi_wip_polls_remaining = qspi_sim_wip_polls;
        hqspi->State = HAL_QSPI_STATE_READY;
    } else if (cmd->Instruction == 0x02U) {
        bool is_ota = false;
        assert(qspi_wel);
        assert(cmd->AddressMode == QSPI_ADDRESS_1_LINE && cmd->AddressSize == QSPI_ADDRESS_24_BITS);
        assert(cmd->DataMode == QSPI_DATA_1_LINE);
        assert(cmd->NbData >= 1U && cmd->NbData <= 256U);
        assert((cmd->Address & 0xFFU) + cmd->NbData <= 256U);
        (void)qspi_test_buffer(cmd->Address, cmd->NbData, &is_ota);
        if (is_ota) {
            assert(display_qspi_ota_quiesced());
        }
        if (os_mutex_inits > 0U) {
            assert(os_mutex_locked);
        }
        qspi_pending_addr = cmd->Address;
        qspi_pending_len = cmd->NbData;
        hqspi->State = HAL_QSPI_STATE_READY;
    } else if (cmd->Instruction == 0x03U) {
        bool is_ota = false;
        assert(cmd->AddressMode == QSPI_ADDRESS_1_LINE && cmd->AddressSize == QSPI_ADDRESS_24_BITS);
        assert(cmd->DataMode == QSPI_DATA_1_LINE && cmd->NbData >= 1U);
        (void)qspi_test_buffer(cmd->Address, cmd->NbData, &is_ota);
        if (is_ota) {
            assert(display_qspi_ota_quiesced());
        }
        if (os_mutex_inits > 0U) {
            assert(os_mutex_locked);
        }
        qspi_pending_addr = cmd->Address;
        qspi_pending_len = cmd->NbData;
        hqspi->State = HAL_QSPI_STATE_READY;
    } else if (cmd->Instruction == 0x05U) {
        assert(cmd->AddressMode == QSPI_ADDRESS_NONE && cmd->DataMode == QSPI_DATA_1_LINE);
        assert(cmd->NbData == 1U);
        qspi_pending_len = 1U;
        hqspi->State = HAL_QSPI_STATE_READY;
    } else {
        assert(false);
    }
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Transmit(QSPI_HandleTypeDef *hqspi, uint8_t *data, uint32_t timeout)
{
    uint8_t *buf;
    uint32_t i;
    assert(hqspi == &QSPIHandle && data != NULL && timeout != 0U);
    assert(hqspi->State == HAL_QSPI_STATE_READY && qspi_pending_inst == 0x02U);
    assert((hqspi->Instance->SR & QUADSPI_SR_BUSY) == 0U);
    record_indirect_clock(hqspi);
    hqspi->State = HAL_QSPI_STATE_BUSY_INDIRECT_TX;
    CLEAR_BIT(hqspi->Instance->CCR, QUADSPI_CCR_FMODE);
    SET_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
    if (fail_qspi_tx) {
        /* Mirror stm32f7xx_hal_qspi.c:1018: resets State = READY while hardware BUSY stays 1. */
        hqspi->State = HAL_QSPI_STATE_READY;
        return HAL_ERROR;
    }
    buf = qspi_test_buffer(qspi_pending_addr, qspi_pending_len, NULL);
    for (i = 0U; i < qspi_pending_len; ++i) {
        buf[i] &= data[i];
    }
    qspi_wel = false;
    qspi_wip_polls_remaining = qspi_sim_wip_polls;
    CLEAR_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
    hqspi->State = HAL_QSPI_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_QSPI_Receive(QSPI_HandleTypeDef *hqspi, uint8_t *data, uint32_t timeout)
{
    assert(hqspi == &QSPIHandle && data != NULL && timeout != 0U);
    assert(hqspi->State == HAL_QSPI_STATE_READY);
    assert(qspi_pending_inst == 0x03U || qspi_pending_inst == 0x05U);
    assert((hqspi->Instance->SR & QUADSPI_SR_BUSY) == 0U);
    record_indirect_clock(hqspi);
    hqspi->State = HAL_QSPI_STATE_BUSY_INDIRECT_RX;
    MODIFY_REG(hqspi->Instance->CCR, QUADSPI_CCR_FMODE, QUADSPI_CCR_FMODE_0);
    SET_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
    if (fail_qspi_rx) {
        /* Mirror stm32f7xx_hal_qspi.c:1094: resets State = READY while hardware BUSY stays 1. */
        hqspi->State = HAL_QSPI_STATE_READY;
        return HAL_ERROR;
    }
    if (qspi_pending_inst == 0x05U) {
        assert(qspi_pending_len == 1U);
        if (qspi_wip_polls_remaining > 0U) {
            qspi_wip_polls_remaining--;
            data[0] = 0x01U;
            ticks += qspi_poll_tick_step;
        } else {
            data[0] = 0x00U;
        }
    } else {
        uint8_t *buf = qspi_test_buffer(qspi_pending_addr, qspi_pending_len, NULL);
        assert(qspi_pending_inst == 0x03U);
        memcpy(data, buf, qspi_pending_len);
    }
    CLEAR_BIT(hqspi->Instance->SR, QUADSPI_SR_BUSY);
    hqspi->State = HAL_QSPI_STATE_READY;
    return HAL_OK;
}

static void seed_early_board_mpu(void)
{
    MPU_Region_InitTypeDef region = {0};
    region.Enable = MPU_REGION_ENABLE;
    region.Number = MPU_REGION_NUMBER0;
    region.BaseAddress = 0x60000000U;
    region.Size = MPU_REGION_SIZE_512MB;
    region.AccessPermission = MPU_REGION_NO_ACCESS;
    region.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;
    region.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
    region.IsShareable = MPU_ACCESS_SHAREABLE;
    region.TypeExtField = MPU_TEX_LEVEL0;
    region.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
    regions[0] = region;
    region.Number = MPU_REGION_NUMBER1;
    region.BaseAddress = 0x80000000U;
    regions[1] = region;
    region.Number = MPU_REGION_NUMBER2;
    region.BaseAddress = 0xC0000000U;
    region.Size = MPU_REGION_SIZE_256MB;
    regions[2] = region;
    region.Number = MPU_REGION_NUMBER3;
    region.BaseAddress = 0x2004C000U;
    region.Size = MPU_REGION_SIZE_16KB;
    region.AccessPermission = MPU_REGION_FULL_ACCESS;
    region.TypeExtField = MPU_TEX_LEVEL1;
    regions[3] = region;
    mpu_enabled = true;
    test_core.CCR = SCB_CCR_DC_Msk;
}

static void reset_external_controller(void)
{
    memset(regions, 0, sizeof regions);
    mpu_enabled = false;
    mpu_disabled_while_dcache_active = false;
    dma_region_dropped = false;
    region5_before_region4 = false;
    sdram_ready = false;
    qspi_ready = false;
    external_bus_stalled = false;
    commands = 0;
    ticks = 0;
    touch_startup_ms = 0;
    touch_ready_at = 0;
    identity_reads = 0;
    touch_reads = 0;
    polling_writes = 0;
    touch_identity = 0x51U;
    first_identity_unstable = false;
    splash_present_before_backlight = false;
    backlight_pin_state = GPIO_PIN_RESET;
    backlight_pin_writes = 0U;
    pwr_clk_enabled = false;
    backup_access_enabled = false;
    bkpsram_clk_enabled = false;
    memset(test_bkpsram, 0, sizeof test_bkpsram);
    memset(&test_quadspi, 0, sizeof test_quadspi);
    memset(&QSPIHandle, 0, sizeof QSPIHandle);
    memset(test_qspi_journal, 0x5AU, sizeof test_qspi_journal);
    memset(test_qspi_ota_dwl, 0x5AU, sizeof test_qspi_ota_dwl);
    memset(test_qspi_ota_receipt, 0x5AU, sizeof test_qspi_ota_receipt);
    memset(qspi_cmd_log, 0, sizeof qspi_cmd_log);
    qspi_cmd_count = 0U;
    qspi_wel = false;
    qspi_wip_polls_remaining = 0U;
    qspi_sim_wip_polls = 2U;
    qspi_poll_tick_step = 5U;
    fail_qspi_cmd_at = 0U;
    fail_qspi_tx = false;
    fail_qspi_rx = false;
    qspi_aborts = 0U;
    qspi_mmap_enables = 0U;
    qspi_last_indirect_sck_hz = 0U;
    qspi_max_indirect_sck_hz = 0U;
    cpsr_reads = 0U;
    memset(cache_trace, 0, sizeof cache_trace);
    cache_trace_count = 0U;
    dcache_clean_calls = 0U;
    dcache_clean_last_addr = 0U;
    dcache_clean_last_size = 0;
    dcache_inv_calls = 0U;
    dcache_inv_last_addr = 0U;
    dcache_inv_last_size = 0;
    dcache_clean_inv_calls = 0U;
    os_event_inits = 0U;
    os_event_clears = 0U;
    os_event_sets_from_isr = 0U;
    os_event_waits = 0U;
    os_mutex_inits = 0U;
    os_mutex_locks = 0U;
    os_mutex_unlocks = 0U;
    os_mutex_locked = false;
    clear_ota_quiesced_on_mutex_lock = false;
    vsync_event_sets_from_isr = 0U;
    vsync_event_waits = 0U;
    dma2d_event_sets_from_isr = 0U;
    dma2d_event_waits = 0U;
    os_event_early_wakeups = 0U;
    simulate_vsync_timeout = false;
    inject_stale_rrif_after_event_clear = false;
    ltdc_irq_priority_set = false;
    ltdc_irq_priority = 0U;
    ltdc_irq_subpriority = 0U;
    ltdc_irq_clears = 0U;
    ltdc_irq_enabled = false;
    dma2d_clk_enabled = false;
    dma2d_irq_priority_set = false;
    dma2d_irq_priority = 0U;
    dma2d_irq_subpriority = 0U;
    dma2d_irq_clears = 0U;
    dma2d_irq_enabled = false;
    dma2d_pending_xfer = false;
    dma2d_pending_blending = false;
    dma2d_pending_src1 = 0U;
    dma2d_pending_src2 = 0U;
    dma2d_pending_dst = 0U;
    dma2d_pending_w = 0U;
    dma2d_pending_h = 0U;
    dma2d_init_calls = 0U;
    dma2d_start_it_calls = 0U;
    dma2d_blend_it_calls = 0U;
    dma2d_poll_calls = 0U;
    dma2d_abort_calls = 0U;
    dma2d_last_mode = 0U;
    simulate_dma2d_error = false;
    simulate_dma2d_timeout = false;
    simulate_dma2d_start_still_high_on_done = false;
    dma2d_timeout_observe_clear = false;
    dma2d_cr_on_timeout = 0U;
    dma2d_cr_on_clear_flag_after_timeout = 0U;
    dma2d_cr_on_abort_entry = 0U;
    dma2d_active_handle = NULL;
    ltdc_set_addr_calls = 0U;
    ltdc_last_addr = 0U;
    ltdc_last_addr_layer = 0U;
    ltdc_set_alpha_calls = 0U;
    ltdc_last_alpha = 0U;
    ltdc_last_alpha_layer = 0U;
    ltdc_config_noreload_calls = 0U;
    ltdc_last_noreload_layer = 0U;
    memset(&ltdc_last_noreload_cfg, 0, sizeof ltdc_last_noreload_cfg);
    ltdc_reload_calls = 0U;
    ltdc_last_reload_type = 0U;
    ltdc_pending_vsync_reload = false;
    ltdc_rr_flag_clears = 0U;
    ltdc_rr_cleared_in_crit = false;
    ltdc_stale_rrif_on_reload = 0U;
    test_primask = 0U;
    test_ipsr = 0U;
    test_basepri = 0U;
    test_faultmask = 0U;
    memset(&test_ltdc, 0, sizeof test_ltdc);
    memset(test_ltdc_layer, 0, sizeof test_ltdc_layer);
    memset(&test_dma2d, 0, sizeof test_dma2d);
    memset((void *)DISPLAY_FB0_ADDR, 0, DISPLAY_FB_BYTES * 2U);
    test_fmc_bank1.BTCR[0] = 0x000030DBU;
    seed_early_board_mpu();
}

static void assert_sdram_and_framebuffer_regions(void)
{
    const MPU_Region_InitTypeDef *fb = region_at(0xC0000000U);
    const MPU_Region_InitTypeDef *fb_end = region_at(0xC007FFFFU);
    const MPU_Region_InitTypeDef *pool = region_at(0xC0080000U);
    const MPU_Region_InitTypeDef *bss = region_at(0xC0500000U);

    assert(dma_region_protected());
    assert(!mpu_disabled_while_dcache_active && !dma_region_dropped);
    assert(region5_before_region4);

    assert(fb != NULL && fb_end == fb);
    assert(fb->Number == MPU_REGION_NUMBER5);
    assert(fb->BaseAddress == 0xC0000000U);
    assert(fb->Size == MPU_REGION_SIZE_512KB);
    assert(fb->AccessPermission == MPU_REGION_FULL_ACCESS);
    assert(fb->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(fb->TypeExtField == MPU_TEX_LEVEL1);
    assert(fb->IsCacheable == MPU_ACCESS_NOT_CACHEABLE);
    assert(fb->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(fb->IsShareable == MPU_ACCESS_SHAREABLE);

    assert(pool != NULL && bss == pool);
    assert(pool->Number == MPU_REGION_NUMBER4);
    assert(pool->BaseAddress == 0xC0000000U);
    assert(pool->Size == MPU_REGION_SIZE_8MB);
    assert(pool->AccessPermission == MPU_REGION_FULL_ACCESS);
    assert(pool->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(pool->TypeExtField == MPU_TEX_LEVEL1);
    assert(pool->IsCacheable == MPU_ACCESS_CACHEABLE);
    assert(pool->IsBufferable == MPU_ACCESS_BUFFERABLE);
    assert(pool->IsShareable == MPU_ACCESS_NOT_SHAREABLE);
}

static void assert_qspi_region(void)
{
    const MPU_Region_InitTypeDef *qspi = region_at(0x90000000U);
    assert(qspi != NULL);
    assert(qspi->Number == MPU_REGION_NUMBER6);
    assert(qspi->BaseAddress == 0x90000000U);
    assert(qspi->Size == MPU_REGION_SIZE_16MB);
    assert(qspi->AccessPermission == MPU_REGION_PRIV_RO_URO);
    assert(qspi->DisableExec == MPU_INSTRUCTION_ACCESS_DISABLE);
    assert(qspi->TypeExtField == MPU_TEX_LEVEL0);
    assert(qspi->IsCacheable == MPU_ACCESS_CACHEABLE);
    assert(qspi->IsBufferable == MPU_ACCESS_NOT_BUFFERABLE);
    assert(qspi->IsShareable == MPU_ACCESS_NOT_SHAREABLE);
}

static uint16_t read_logical_pixel(const uint16_t *fb, uint32_t x, uint32_t y)
{
    size_t phys_x = (size_t)(DISPLAY_WIDTH - 1U - x);
    size_t phys_y = (size_t)(DISPLAY_HEIGHT - 1U - y);
    return fb[phys_y * DISPLAY_WIDTH + phys_x];
}

static void check_running_display(void)
{
    const uint16_t pixels[] = {0x1234, 0x5678};
    const uint16_t rect2x2[] = {0x1111, 0x2222, 0x3333, 0x4444};
    const uint16_t *fb0 = (const uint16_t *)DISPLAY_FB0_ADDR;
    const uint16_t *fb1 = (const uint16_t *)DISPLAY_FB1_ADDR;
    DisplayDiagnostics diag;
    DisplayTouch touch;
    speculative_read(0x60000000U);
    speculative_read(0x91000000U);
    assert(!external_bus_stalled);
    test_ltdc.CPSR = 200U;
    cpsr_reads = 0U;
    /* Frame 1 writes into FB1 (back buffer) and flips active_fb -> 1. */
    assert(display_flush(0, 0, 1, 0, pixels));
    assert(cpsr_reads == 0U && test_ltdc.CPSR == 200U);
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 1U);
    assert(read_logical_pixel(fb1, 0U, 0U) == 0x1234U);
    assert(read_logical_pixel(fb1, 1U, 0U) == 0x5678U);
    /* Frame 2 syncs Frame 1 dirty rect into FB0, writes rect2x2 into FB0, and flips -> 0. */
    assert(display_flush(10, 20, 11, 21, rect2x2));
    assert(cpsr_reads == 0U);
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 0U);
    assert(read_logical_pixel(fb0, 0U, 0U) == 0x1234U);
    assert(read_logical_pixel(fb0, 1U, 0U) == 0x5678U);
    assert(read_logical_pixel(fb0, 10U, 20U) == 0x1111U);
    assert(read_logical_pixel(fb0, 11U, 20U) == 0x2222U);
    assert(read_logical_pixel(fb0, 10U, 21U) == 0x3333U);
    assert(read_logical_pixel(fb0, 11U, 21U) == 0x4444U);

    {
        uint32_t reads_before = touch_reads;
        assert(display_touch(&touch) && touch.pressed &&
               touch_reads == reads_before + 1U &&
               touch.x == (DISPLAY_WIDTH - 1U - 48U) &&
               touch.y == (DISPLAY_HEIGHT - 1U - 32U) &&
               touch.gesture == DISPLAY_GESTURE_MOVE_RIGHT &&
               touch.point_count == 1U &&
               touch.weight == 25U &&
               !touch.pressed2);
    }
}

static void check_double_buffer_vsync_and_layers(void)
{
    uint16_t rect_a[16 * 8];
    uint16_t rect_b[16 * 8];
    uint16_t rect_c1[4 * 4];
    uint16_t rect_c2[4 * 4];
    uint16_t rect_d[4 * 4];
    const uint16_t *fb0 = (const uint16_t *)DISPLAY_FB0_ADDR;
    const uint16_t *fb1 = (const uint16_t *)DISPLAY_FB1_ADDR;
    const MPU_Region_InitTypeDef *fb0_reg;
    const MPU_Region_InitTypeDef *fb1_end_reg;
    DisplayDiagnostics diag;
    uint16_t *hud;
    uint32_t x;
    uint32_t y;
    size_t i;

    /* Dual-FB init & MPU Region 5 coverage. */
    assert(DISPLAY_FB0_ADDR == 0xC0000000U);
    assert(DISPLAY_FB1_ADDR == 0xC003FC00U);
    assert(DISPLAY_FB_BYTES == 261120U);
    assert(DISPLAY_FB1_ADDR + DISPLAY_FB_BYTES <= 0xC0080000U);
    assert(display_framebuffer(0U) == (uint16_t *)DISPLAY_FB0_ADDR);
    assert(display_framebuffer(1U) == (uint16_t *)DISPLAY_FB1_ADDR);
    assert(display_framebuffer(2U) == NULL);
    assert(memcmp(fb0, fb1, DISPLAY_FB_BYTES) == 0);
    fb0_reg = region_at(DISPLAY_FB0_ADDR);
    fb1_end_reg = region_at(DISPLAY_FB1_ADDR + DISPLAY_FB_BYTES - 1U);
    assert(fb0_reg != NULL && fb1_end_reg == fb0_reg);
    assert(fb0_reg->Number == MPU_REGION_NUMBER5 &&
           fb0_reg->IsCacheable == MPU_ACCESS_NOT_CACHEABLE);
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 0U && diag.layer0_alpha == 255U && !diag.hud_visible &&
           diag.vsync_waits == 0U && diag.vsync_timeouts == 0U);

    /* Enable task-mode VSYNC & DMA2D sync (mimicking post-os_init() PRIMASK=1 in main.c). */
    test_primask = 1U;
    assert(display_enable_task_sync());
    assert(test_primask == 1U);
    assert(os_event_inits == 1U && os_mutex_inits == 1U && ltdc_irq_priority_set &&
           ltdc_irq_priority == 8U && ltdc_irq_subpriority == 0U &&
           ltdc_irq_clears == 1U && ltdc_irq_enabled);
    assert(dma2d_clk_enabled && dma2d_irq_priority_set &&
           dma2d_irq_priority == 7U && dma2d_irq_subpriority == 0U &&
           dma2d_irq_clears == 1U && dma2d_irq_enabled);
    /* Idempotent once enabled. */
    assert(display_enable_task_sync());
    assert(os_event_inits == 1U && os_mutex_inits == 1U);
    test_primask = 0U;

    /* Prepare distinct patterns for rolling dirty-union sync checks. */
    for (i = 0U; i < sizeof rect_a / sizeof rect_a[0]; ++i) {
        rect_a[i] = (uint16_t)(0xA000U | (uint16_t)i);
        rect_b[i] = (uint16_t)(0xB000U | (uint16_t)i);
    }
    for (i = 0U; i < sizeof rect_c1 / sizeof rect_c1[0]; ++i) {
        rect_c1[i] = (uint16_t)(0xC100U | (uint16_t)i);
        rect_c2[i] = (uint16_t)(0xC200U | (uint16_t)i);
        rect_d[i] = (uint16_t)(0xD000U | (uint16_t)i);
    }

    /* Frame 1: dirty rect A = (0, 0, 15, 7) with is_last = true -> FB1 + VSYNC IRQ flip. */
    test_ltdc.CPSR = 200U;
    cpsr_reads = 0U;
    assert(display_flush_ex(0, 0, 15, 7, rect_a, true));
    assert(cpsr_reads == 0U && test_ltdc.CPSR == 200U);
    assert(ltdc_set_addr_calls == 1U && ltdc_last_addr == DISPLAY_FB1_ADDR &&
           ltdc_last_addr_layer == 0U);
    assert(ltdc_last_reload_type == LTDC_RELOAD_VERTICAL_BLANKING);
    assert(vsync_event_waits == 1U && vsync_event_sets_from_isr == 1U);
    display_get_diagnostics(&diag);
    assert(diag.vsync_waits == 1U && diag.vsync_timeouts == 0U && diag.active_fb == 1U);
    for (y = 0U; y < 8U; ++y) {
        for (x = 0U; x < 16U; ++x) {
            assert(read_logical_pixel(fb1, x, y) == rect_a[y * 16U + x]);
        }
    }

    /* Frame 2: disjoint rect B = (20, 10, 35, 17) -> FB0 gets DMA2D-synced A AND new B. */
    assert(display_flush_ex(20, 10, 35, 17, rect_b, true));
    assert(cpsr_reads == 0U);
    assert(ltdc_set_addr_calls == 2U && ltdc_last_addr == DISPLAY_FB0_ADDR &&
           ltdc_last_addr_layer == 0U);
    assert(ltdc_last_reload_type == LTDC_RELOAD_VERTICAL_BLANKING);
    assert(vsync_event_waits == 2U && vsync_event_sets_from_isr == 2U);
    assert(dma2d_event_waits >= 1U && dma2d_event_sets_from_isr >= 1U);
    display_get_diagnostics(&diag);
    assert(diag.vsync_waits == 2U && diag.vsync_timeouts == 0U && diag.active_fb == 0U &&
           diag.dma2d_ops >= 1U && diag.dma2d_errors == 0U);
    for (y = 0U; y < 8U; ++y) {
        for (x = 0U; x < 16U; ++x) {
            assert(read_logical_pixel(fb0, x, y) == rect_a[y * 16U + x]);
            assert(read_logical_pixel(fb0, 20U + x, 10U + y) == rect_b[y * 16U + x]);
        }
    }

    /* Frame 3: multi-rect partial frame (C1 with is_last=false, C2 with is_last=true). */
    assert(display_flush_ex(2, 3, 5, 6, rect_c1, false));
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 0U && diag.vsync_waits == 2U && ltdc_set_addr_calls == 2U);
    assert(display_flush_ex(40, 20, 43, 23, rect_c2, true));
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 1U && diag.vsync_waits == 3U && ltdc_set_addr_calls == 3U);
    /* Frame 4: disjoint D triggers union(C1, C2) sync from FB1 -> FB0. */
    assert(display_flush_ex(100, 50, 103, 53, rect_d, true));
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 0U && diag.vsync_waits == 4U);
    for (y = 0U; y < 4U; ++y) {
        for (x = 0U; x < 4U; ++x) {
            assert(read_logical_pixel(fb0, 2U + x, 3U + y) == rect_c1[y * 4U + x]);
            assert(read_logical_pixel(fb0, 40U + x, 20U + y) == rect_c2[y * 4U + x]);
            assert(read_logical_pixel(fb0, 100U + x, 50U + y) == rect_d[y * 4U + x]);
        }
    }

    /* Direct mode present hook. */
    assert(!display_present_framebuffer(2U));
    assert(display_present_framebuffer(1U));
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 1U && diag.vsync_waits == 5U && ltdc_last_addr == DISPLAY_FB1_ADDR);
    assert(display_present_framebuffer(0U));
    display_get_diagnostics(&diag);
    assert(diag.active_fb == 0U && diag.vsync_waits == 6U && ltdc_last_addr == DISPLAY_FB0_ADDR);

    /* VSYNC timeout safety: os_event_wait returns OS_TIMEOUT without hanging. */
    simulate_vsync_timeout = true;
    assert(display_flush_ex(0, 0, 3, 3, rect_d, true));
    simulate_vsync_timeout = false;
    display_get_diagnostics(&diag);
    assert(diag.vsync_waits == 7U && diag.vsync_timeouts == 1U && diag.active_fb == 1U);
    assert((test_ltdc.IER & LTDC_IT_RR) == 0U);
    assert((test_ltdc.SRCR & LTDC_SRCR_IMR) != 0U);
    /* Subsequent flush still works cleanly with VSYNC IRQ. */
    assert(display_flush_ex(8, 8, 11, 11, rect_c1, true));
    display_get_diagnostics(&diag);
    assert(diag.vsync_waits == 8U && diag.vsync_timeouts == 1U && diag.active_fb == 0U);
    for (y = 0U; y < 4U; ++y) {
        for (x = 0U; x < 4U; ++x) {
            assert(read_logical_pixel(fb0, x, y) == rect_d[y * 4U + x]);
            assert(read_logical_pixel(fb0, 8U + x, 8U + y) == rect_c1[y * 4U + x]);
        }
    }

    /* Odd start x1, odd widths (1, 2, 3, 11, 19) verify 32-bit word-pair 180-deg flush parity. */
    {
        static const uint32_t widths[] = {1U, 2U, 3U, 11U, 19U};
        uint16_t odd_buf[19U * 3U];
        uint32_t wi;
        for (wi = 0U; wi < sizeof widths / sizeof widths[0]; ++wi) {
            uint32_t w = widths[wi];
            uint32_t x0 = 1U + wi * 3U; /* alternates odd and even phys_x1 alignment */
            uint32_t y0 = 60U + wi * 4U;
            const uint16_t *active_ptr;
            for (y = 0U; y < 3U; ++y) {
                for (x = 0U; x < w; ++x) {
                    odd_buf[y * w + x] = (uint16_t)(0x1200U + wi * 0x0100U + y * 32U + x);
                }
            }
            assert(display_flush_ex((int32_t)x0, (int32_t)y0,
                                    (int32_t)(x0 + w - 1U), (int32_t)(y0 + 2U),
                                    odd_buf, true));
            display_get_diagnostics(&diag);
            active_ptr = diag.active_fb == 0U ? fb0 : fb1;
            for (y = 0U; y < 3U; ++y) {
                for (x = 0U; x < w; ++x) {
                    assert(read_logical_pixel(active_ptr, x0 + x, y0 + y) == odd_buf[y * w + x]);
                }
            }
        }
    }

    /* D-Cache range clean rules: Region 5 no-op, D-Cache off no-op, Region 4 aligned clean. */
    dcache_clean_calls = 0U;
    display_dcache_clean_range((const void *)DISPLAY_FB0_ADDR, 64U);
    display_dcache_clean_range((const void *)DISPLAY_FB1_ADDR, DISPLAY_FB_BYTES);
    assert(dcache_clean_calls == 0U);
    display_dcache_clean_range((const void *)0xC0100005U, 30U);
    assert(dcache_clean_calls == 1U && dcache_clean_last_addr == 0xC0100000U &&
           dcache_clean_last_size == 64);
    test_core.CCR = 0U;
    display_dcache_clean_range((const void *)0xC0100000U, 64U);
    assert(dcache_clean_calls == 1U && dcache_inv_calls == 0U && dcache_clean_inv_calls == 0U);
    test_core.CCR = SCB_CCR_DC_Msk;

    /* Layer 0 constant alpha fade against black background. */
    assert(display_set_alpha(48U));
    assert(ltdc_set_alpha_calls == 1U && ltdc_last_alpha == 48U && ltdc_last_alpha_layer == 0U);
    assert(ltdc_last_reload_type == LTDC_RELOAD_VERTICAL_BLANKING);
    display_get_diagnostics(&diag);
    assert(diag.layer0_alpha == 48U);
    assert(display_set_alpha(255U));
    display_get_diagnostics(&diag);
    assert(diag.layer0_alpha == 255U);

    /* Layer 1 HUD lifecycle (180-degree rotated physical window + PAxCA blending + D-Cache clean). */
    hud = display_hud_buffer();
    assert(hud != NULL && ((uintptr_t)hud & 31U) == 0U);
    dcache_clean_calls = 0U;
    ltdc_config_noreload_calls = 0U;
    assert(display_hud_show(8U, 220U));
    assert(dcache_clean_calls == 1U &&
           dcache_clean_last_addr == (uintptr_t)hud &&
           dcache_clean_last_size == (int32_t)(DISPLAY_HUD_WIDTH * DISPLAY_HUD_HEIGHT * 2U));
    assert(ltdc_config_noreload_calls == 1U && ltdc_last_noreload_layer == 1U);
    assert(ltdc_last_noreload_cfg.WindowX0 == 0U &&
           ltdc_last_noreload_cfg.WindowX1 == DISPLAY_WIDTH &&
           ltdc_last_noreload_cfg.WindowY0 == (DISPLAY_HEIGHT - DISPLAY_HUD_HEIGHT - 8U) &&
           ltdc_last_noreload_cfg.WindowY1 == (DISPLAY_HEIGHT - 8U) &&
           ltdc_last_noreload_cfg.PixelFormat == LTDC_PIXEL_FORMAT_RGB565 &&
           ltdc_last_noreload_cfg.Alpha == 220U &&
           ltdc_last_noreload_cfg.Alpha0 == 0U &&
           ltdc_last_noreload_cfg.Backcolor.Red == 0U &&
           ltdc_last_noreload_cfg.Backcolor.Green == 0U &&
           ltdc_last_noreload_cfg.Backcolor.Blue == 0U &&
           ltdc_last_noreload_cfg.BlendingFactor1 == LTDC_BLENDING_FACTOR1_PAxCA &&
           ltdc_last_noreload_cfg.BlendingFactor2 == LTDC_BLENDING_FACTOR2_PAxCA &&
           ltdc_last_noreload_cfg.ImageWidth == DISPLAY_HUD_WIDTH &&
           ltdc_last_noreload_cfg.ImageHeight == DISPLAY_HUD_HEIGHT &&
           ltdc_last_noreload_cfg.FBStartAdress == (uint32_t)(uintptr_t)hud);
    assert(ltdc_last_reload_type == LTDC_RELOAD_VERTICAL_BLANKING);
    assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
           (test_ltdc.IER & LTDC_IT_RR) == 0U &&
           (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
    assert((test_ltdc_layer[1].CR & LTDC_LxCR_LEN) != 0U);
    display_get_diagnostics(&diag);
    assert(diag.hud_visible);

    /* Boundary check: y_pos = 236 fits exactly (236 + 36 == 272 -> WindowY0=0, WindowY1=36). */
    assert(display_hud_show(236U, 200U));
    assert(ltdc_last_noreload_cfg.WindowY0 == 0U &&
           ltdc_last_noreload_cfg.WindowY1 == DISPLAY_HUD_HEIGHT);

    /* Out-of-bounds y_pos rejected without touching LTDC Layer 1. */
    {
        uint32_t before = ltdc_config_noreload_calls;
        assert(!display_hud_show(250U, 220U));
        assert(!display_hud_show(65520U, 220U));
        assert(ltdc_config_noreload_calls == before);
    }

    /* Serialization & stale-RRIF safety: HUD show, alpha fade, and HUD hide before flush. */
    {
        uint16_t patch[4 * 4];
        uint32_t waits_before;
        uint32_t isrs_before;
        uint32_t timeouts_before;
        uint32_t reloads_before;
        uint32_t fb_before;
        for (i = 0U; i < sizeof patch / sizeof patch[0]; ++i) {
            patch[i] = (uint16_t)(0x5500U | (uint16_t)i);
        }
        display_get_diagnostics(&diag);
        waits_before = diag.vsync_waits;
        timeouts_before = diag.vsync_timeouts;
        fb_before = diag.active_fb;
        isrs_before = vsync_event_sets_from_isr;
        os_event_early_wakeups = 0U;
        ltdc_stale_rrif_on_reload = 0U;

        /* Inject stale RRIF after os_event_clear() to verify atomic clear inside critical section. */
        inject_stale_rrif_after_event_clear = true;
        assert(display_hud_show(12U, 210U));
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        assert(display_flush_ex(12, 12, 15, 15, patch, true));
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        display_get_diagnostics(&diag);
        assert(diag.active_fb == (1U - fb_before));
        for (y = 0U; y < 4U; ++y) {
            for (x = 0U; x < 4U; ++x) {
                const uint16_t *active = (diag.active_fb == 0U) ? fb0 : fb1;
                assert(read_logical_pixel(active, 12U + x, 12U + y) == patch[y * 4U + x]);
            }
        }

        assert(display_set_alpha(180U));
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        assert(display_flush_ex(16, 16, 19, 19, patch, true));
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        assert(ltdc_stale_rrif_on_reload == 0U && os_event_early_wakeups == 0U);
        display_get_diagnostics(&diag);
        assert(diag.vsync_waits == waits_before + 4U &&
               diag.vsync_timeouts == timeouts_before &&
               vsync_event_sets_from_isr == isrs_before + 4U &&
               diag.active_fb == fb_before &&
               diag.layer0_alpha == 180U);
        for (y = 0U; y < 4U; ++y) {
            for (x = 0U; x < 4U; ++x) {
                const uint16_t *active = (diag.active_fb == 0U) ? fb0 : fb1;
                assert(read_logical_pixel(active, 16U + x, 16U + y) == patch[y * 4U + x]);
            }
        }

        /* With VSYNC stalled, injected stale RRIF must NOT trigger a false early wakeup. */
        simulate_vsync_timeout = true;
        assert(display_flush_ex(20, 20, 23, 23, patch, true));
        simulate_vsync_timeout = false;
        inject_stale_rrif_after_event_clear = false;
        display_get_diagnostics(&diag);
        assert(diag.vsync_waits == waits_before + 5U &&
               diag.vsync_timeouts == timeouts_before + 1U &&
               vsync_event_sets_from_isr == isrs_before + 4U &&
               ltdc_stale_rrif_on_reload == 0U &&
               os_event_early_wakeups == 0U);
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        assert(display_set_alpha(255U));

        /* Hide disables Layer 1 via VSYNC reload and settles cleanly before the next flush. */
        reloads_before = ltdc_reload_calls;
        display_hud_hide();
        assert((test_ltdc_layer[1].CR & LTDC_LxCR_LEN) == 0U);
        assert((test_ltdc.SRCR & LTDC_SRCR_VBR) == 0U &&
               (test_ltdc.IER & LTDC_IT_RR) == 0U &&
               (test_ltdc.ISR & LTDC_ISR_RRIF) == 0U);
        assert(ltdc_reload_calls == reloads_before + 1U &&
               ltdc_last_reload_type == LTDC_RELOAD_VERTICAL_BLANKING);
        display_get_diagnostics(&diag);
        assert(!diag.hud_visible);
        assert(display_flush_ex(24, 24, 27, 27, patch, true));
        display_get_diagnostics(&diag);
        assert(diag.active_fb == fb_before);
    }
}

static void check_bkpsram_and_qspi_storage(void)
{
    uint32_t words_out[512];
    uint32_t words_in[512];
    uint8_t tx_buf[300];
    uint8_t rx_buf[300];
    size_t capacity = 0U;
    size_t i;

    assert(pwr_clk_enabled && backup_access_enabled && bkpsram_clk_enabled);

    /* BKPSRAM: 512-word round-trip across both 2 KiB slots, plus alignment & bounds checks. */
    for (i = 0U; i < 512U; ++i) {
        words_out[i] = UINT32_C(0xA5000000) | (uint32_t)i;
    }
    assert(!display_bkpsram_write_words(0U, NULL, 512U));
    assert(!display_bkpsram_read_words(0U, NULL, 512U));
    assert(!display_bkpsram_write_words(0U, words_out, 0U));
    assert(!display_bkpsram_read_words(0U, words_in, 0U));
    assert(!display_bkpsram_write_words(2U, words_out, 512U));
    assert(!display_bkpsram_read_words(2U, words_in, 512U));
    assert(!display_bkpsram_write_words(2048U, words_out, 513U));
    assert(!display_bkpsram_read_words(2048U, words_in, 513U));
    assert(!display_bkpsram_write_words(4096U, words_out, 1U));
    assert(!display_bkpsram_read_words(4096U, words_in, 1U));

    assert(display_bkpsram_write_words(2048U, words_out, 512U));
    memset(words_in, 0, sizeof words_in);
    assert(display_bkpsram_read_words(2048U, words_in, 512U));
    assert(memcmp(words_out, words_in, sizeof words_out) == 0);

    /* QSPI journal bounds: reject font region (< 0x00FFE000), unaligned erase, and > 0x01000000. */
    qspi_cmd_count = 0U;
    assert(!display_qspi_erase_4k(0x00000000U));
    assert(!display_qspi_erase_4k(0x007FB000U));
    assert(!display_qspi_erase_4k(0x00800000U));
    assert(!display_qspi_erase_4k(0x009FF000U));
    assert(!display_qspi_erase_4k(0x00FFD000U));
    assert(!display_qspi_erase_4k(0x00FFE800U));
    assert(!display_qspi_erase_4k(0x01000000U));
    assert(!display_qspi_write(0x00000000U, tx_buf, 16U));
    assert(!display_qspi_write(0x00800000U, tx_buf, 16U));
    assert(!display_qspi_write(0x00FFDFFFU, tx_buf, 2U));
    assert(!display_qspi_write(0x00FFFF00U, tx_buf, 257U));
    assert(!display_qspi_read(0x007BD000U, rx_buf, 16U));
    assert(!display_qspi_read(0x009FFFFFU, rx_buf, 2U));
    assert(!display_qspi_read(0x00FFFF00U, rx_buf, 257U));
    assert(!display_qspi_write(0x00FFE000U, tx_buf, SIZE_MAX));
    assert(!display_qspi_read(UINT32_MAX, rx_buf, 1U));
    assert(qspi_cmd_count == 0U && normal_read(0x90000000U));

    /* Erase 4 KB subsector at 0x00FFE000: slows prescaler <= 50 MHz, restores 108 MHz + MMAP + MPU6. */
    qspi_cmd_count = 0U;
    qspi_last_indirect_sck_hz = 0U;
    qspi_max_indirect_sck_hz = 0U;
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) == 1U);
    assert(display_qspi_erase_4k(0x00FFE000U));
    assert(qspi_last_indirect_sck_hz == 36000000U && qspi_max_indirect_sck_hz <= 50000000U);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);
    assert(qspi_cmd_count >= 3U && qspi_cmd_log[0] == 0x06U && qspi_cmd_log[1] == 0x20U && qspi_cmd_log[2] == 0x05U);

    /* Cross-page write (offset 0x00FFE080, 300 B -> 128 B + 172 B without crossing 256 B boundary) + read back. */
    for (i = 0U; i < sizeof tx_buf; ++i) {
        tx_buf[i] = (uint8_t)(i ^ 0x3CU);
    }
    qspi_cmd_count = 0U;
    assert(display_qspi_write(0x00FFE080U, tx_buf, sizeof tx_buf));
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(qspi_cmd_log[0] == 0x06U && qspi_cmd_log[1] == 0x02U && qspi_cmd_log[2] == 0x05U);

    memset(rx_buf, 0, sizeof rx_buf);
    qspi_cmd_count = 0U;
    qspi_last_indirect_sck_hz = 0U;
    assert(display_qspi_read(0x00FFE080U, rx_buf, sizeof rx_buf));
    assert(qspi_cmd_count == 1U && qspi_cmd_log[0] == 0x03U);
    assert(qspi_last_indirect_sck_hz == 36000000U && qspi_max_indirect_sck_hz <= 50000000U);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(memcmp(tx_buf, rx_buf, sizeof tx_buf) == 0);
    assert(!external_bus_stalled && normal_read(0x90000000U));

    /* Idle MMAP (QUADSPI_SR_BUSY == 0): HAL_QSPI_Abort skips clearing CCR.FMODE; enter_qspi_indirect must clear it. */
    CLEAR_BIT(QUADSPI->SR, QUADSPI_SR_BUSY);
    memset(rx_buf, 0, sizeof rx_buf);
    assert(display_qspi_read(0x00FFE080U, rx_buf, sizeof rx_buf));
    assert(memcmp(tx_buf, rx_buf, sizeof tx_buf) == 0);
    assert(!external_bus_stalled && normal_read(0x90000000U));

    /* Failure 1: HAL_QSPI_Command timeout leaves State == HAL_QSPI_STATE_ERROR (0x04U) + QUADSPI_SR_BUSY == 1. */
    qspi_cmd_count = 0U;
    fail_qspi_cmd_at = 2U;
    assert(!display_qspi_write(0x00FFE800U, tx_buf, 64U));
    fail_qspi_cmd_at = 0U;
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);

    /* Failure 2: HAL_QSPI_Transmit timeout resets State == HAL_QSPI_STATE_READY (0x01U) with QUADSPI_SR_BUSY == 1! */
    fail_qspi_tx = true;
    assert(!display_qspi_write(0x00FFE800U, tx_buf, 64U));
    fail_qspi_tx = false;
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);

    /* Failure 3: HAL_QSPI_Receive timeout resets State == HAL_QSPI_STATE_READY (0x01U) with QUADSPI_SR_BUSY == 1! */
    fail_qspi_rx = true;
    assert(!display_qspi_read(0x00FFE080U, rx_buf, 64U));
    fail_qspi_rx = false;
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);

    /* WIP polling timeout (> 800 ms on erase) returns false and STILL restores prescaler + MMAP + MPU6! */
    qspi_sim_wip_polls = 20U;
    qspi_poll_tick_step = 100U;
    assert(!display_qspi_erase_4k(0x00FFF000U));
    qspi_sim_wip_polls = 2U;
    qspi_poll_tick_step = 5U;
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);

    /* Subsequent read after all failure recoveries still succeeds at <= 50 MHz and restores custom ClockPrescaler. */
    QSPIHandle.Init.ClockPrescaler = 2U;
    CLEAR_BIT(QUADSPI->SR, QUADSPI_SR_BUSY);
    MODIFY_REG(QUADSPI->CR, QUADSPI_CR_PRESCALER, (2U << QUADSPI_CR_PRESCALER_Pos));
    SET_BIT(QUADSPI->SR, QUADSPI_SR_BUSY);
    memset(rx_buf, 0, sizeof rx_buf);
    assert(display_qspi_read(0x00FFE080U, rx_buf, sizeof rx_buf));
    assert(memcmp(tx_buf, rx_buf, sizeof tx_buf) == 0);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) == 2U);
    QSPIHandle.Init.ClockPrescaler = 1U;
    CLEAR_BIT(QUADSPI->SR, QUADSPI_SR_BUSY);
    MODIFY_REG(QUADSPI->CR, QUADSPI_CR_PRESCALER, (1U << QUADSPI_CR_PRESCALER_Pos));
    SET_BIT(QUADSPI->SR, QUADSPI_SR_BUSY);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked && os_mutex_locks > 0U);
}

static void check_qspi_ota_storage(void)
{
    static uint8_t tx_page[5000];
    static uint8_t rx_page[5000];
    size_t capacity = 0U;
    uint32_t locks_before;
    size_t i;

    for (i = 0U; i < sizeof tx_page; ++i) {
        tx_page[i] = (uint8_t)((i * 37U + 0x19U) & 0xFFU);
    }

    /* Starts unquiesced: fail closed with zero QSPI commands issued. */
    assert(!display_qspi_ota_quiesced());
    qspi_cmd_count = 0U;
    locks_before = os_mutex_locks;
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_DWL_BASE, rx_page, 16U));
    assert(!display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE));
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, tx_page, 16U));
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_RECEIPT_BASE, rx_page, 16U));
    assert(!display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_RECEIPT_BASE));
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_RECEIPT_BASE, tx_page, 16U));
    assert(qspi_cmd_count == 0U && os_mutex_locks == locks_before &&
           os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);
    assert(normal_read(0x90000000U) && !external_bus_stalled);

    /* Enable OTA quiesce guard. */
    display_qspi_set_ota_quiesced(true);
    assert(display_qspi_ota_quiesced());
    assert(os_mutex_locks == locks_before + 1U && os_mutex_locks == os_mutex_unlocks);

    /* Reject forbidden zones, cross-region spans, wrap-around, unaligned erase, zero-len, NULL. */
    qspi_cmd_count = 0U;
    locks_before = os_mutex_locks;
    assert(!display_qspi_ota_read(0x00000000U, rx_page, 16U));
    assert(!display_qspi_ota_erase_4k(0x00000000U));
    assert(!display_qspi_ota_write(0x00000000U, tx_page, 16U));
    assert(!display_qspi_ota_erase_4k(0x007FF000U));
    assert(!display_qspi_ota_write(0x007FF000U, tx_page, 4096U));
    assert(!display_qspi_ota_read(0x007FFFFFU, rx_page, 2U));
    assert(!display_qspi_ota_write(0x007FFFFFU, tx_page, 2U));
    assert(!display_qspi_ota_erase_4k(0x008C1000U));
    assert(!display_qspi_ota_read(0x008C1000U, rx_page, 16U));
    assert(!display_qspi_ota_write(0x008C1000U, tx_page, 16U));
    assert(!display_qspi_ota_write(0x008C0F00U, tx_page, 512U));
    assert(!display_qspi_ota_read(0x008C0F00U, rx_page, 512U));
    assert(!display_qspi_ota_write(0x00800000U, tx_page, 0x001FE000U));
    assert(!display_qspi_ota_read(0x009FCFFFU, rx_page, 2U));
    assert(!display_qspi_ota_erase_4k(0x009FE000U));
    assert(!display_qspi_ota_write(0x009FE000U, tx_page, 16U));
    assert(!display_qspi_ota_read(0x009FE000U, rx_page, 16U));
    assert(!display_qspi_ota_erase_4k(0x009FF000U));
    assert(!display_qspi_ota_write(0x009FDFF0U, tx_page, 32U));
    assert(!display_qspi_ota_erase_4k(0x00FFE000U));
    assert(!display_qspi_ota_write(0x00FFE000U, tx_page, 16U));
    assert(!display_qspi_ota_read(0x00FFE000U, rx_page, 16U));
    assert(!display_qspi_ota_erase_4k(0x00800100U));
    assert(!display_qspi_ota_erase_4k(0x008C0800U));
    assert(!display_qspi_ota_erase_4k(0x009FD800U));
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, tx_page, 0U));
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_DWL_BASE, rx_page, 0U));
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, NULL, 16U));
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_DWL_BASE, NULL, 16U));
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, tx_page, SIZE_MAX));
    assert(!display_qspi_ota_read(UINT32_MAX, rx_page, 1U));
    assert(qspi_cmd_count == 0U && os_mutex_locks == locks_before &&
           os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);
    assert(normal_read(0x90000000U) && !external_bus_stalled);

    /* Valid DWL start (multi-page 4096 B + multi-chunk 5000 B readback), trailer 0x008C0000, receipt 0x009FD000. */
    qspi_cmd_count = 0U;
    assert(display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE));
    assert(display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE + 4096U));
    assert(display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, tx_page, sizeof tx_page));
    memset(rx_page, 0, sizeof rx_page);
    assert(display_qspi_ota_read(DISPLAY_QSPI_OTA_DWL_BASE, rx_page, sizeof rx_page));
    assert(memcmp(tx_page, rx_page, sizeof tx_page) == 0);
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(((QUADSPI->CR & QUADSPI_CR_PRESCALER) >> QUADSPI_CR_PRESCALER_Pos) ==
           (QSPIHandle.Init.ClockPrescaler & 0xFFU));
    assert(!external_bus_stalled && normal_read(0x90000000U));
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    assert(display_qspi_ota_erase_4k(0x008C0000U));
    assert(display_qspi_ota_write(0x008C0000U, tx_page, 4096U));
    memset(rx_page, 0, 4096U);
    assert(display_qspi_ota_read(0x008C0000U, rx_page, 4096U));
    assert(memcmp(tx_page, rx_page, 4096U) == 0);
    assert(normal_read(0x90000000U) && !external_bus_stalled);

    assert(display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_RECEIPT_BASE));
    assert(display_qspi_ota_write(DISPLAY_QSPI_OTA_RECEIPT_BASE, tx_page + 123U, 4096U));
    memset(rx_page, 0, 4096U);
    assert(display_qspi_ota_read(DISPLAY_QSPI_OTA_RECEIPT_BASE, rx_page, 4096U));
    assert(memcmp(tx_page + 123U, rx_page, 4096U) == 0);
    assert(normal_read(0x90000000U) && !external_bus_stalled);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    /* Failure recovery on TX/RX restores MMAP, MPU6, prescaler, and releases mutex. */
    fail_qspi_tx = true;
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_RECEIPT_BASE, tx_page, 64U));
    fail_qspi_tx = false;
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(normal_read(0x90000000U) && !external_bus_stalled);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    fail_qspi_rx = true;
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_RECEIPT_BASE, rx_page, 64U));
    fail_qspi_rx = false;
    assert(QSPIHandle.State == HAL_QSPI_STATE_BUSY_MEM_MAPPED && qspi_ready);
    assert(normal_read(0x90000000U) && !external_bus_stalled);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    /* Race guard: clearing ota_quiesced while waiting on qspi_mutex fails closed with zero commands. */
    qspi_cmd_count = 0U;
    clear_ota_quiesced_on_mutex_lock = true;
    assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, tx_page, 16U));
    assert(!display_qspi_ota_quiesced() && qspi_cmd_count == 0U);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);
    assert(normal_read(0x90000000U) && !external_bus_stalled);

    display_qspi_set_ota_quiesced(true);
    clear_ota_quiesced_on_mutex_lock = true;
    assert(!display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE));
    assert(!display_qspi_ota_quiesced() && qspi_cmd_count == 0U);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    display_qspi_set_ota_quiesced(true);
    clear_ota_quiesced_on_mutex_lock = true;
    assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_RECEIPT_BASE, rx_page, 16U));
    assert(!display_qspi_ota_quiesced() && qspi_cmd_count == 0U);
    assert(os_mutex_locks == os_mutex_unlocks && !os_mutex_locked);

    /* Clearing quiesce blocks subsequent calls again. */
    display_qspi_set_ota_quiesced(true);
    display_qspi_set_ota_quiesced(false);
    assert(!display_qspi_ota_quiesced());
    qspi_cmd_count = 0U;
    assert(!display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE));
    assert(qspi_cmd_count == 0U);

    /* Leave quiesce active so the subsequent display_init() verifies reset to false. */
    display_qspi_set_ota_quiesced(true);
    assert(display_qspi_ota_quiesced());
}

static void check_dma2d_engine(void)
{
    uint16_t *r4_dst = (uint16_t *)(uintptr_t)UINT32_C(0xC0100000);
    uint16_t *r4_src16 = (uint16_t *)(uintptr_t)UINT32_C(0xC0200004);
    uint32_t *r4_src32 = (uint32_t *)(uintptr_t)UINT32_C(0xC0240004);
    uint16_t *r5_dst = (uint16_t *)(uintptr_t)UINT32_C(0xC0000040);
    const uint16_t *fb0 = (const uint16_t *)DISPLAY_FB0_ADDR;
    const uint16_t *fb1 = (const uint16_t *)DISPLAY_FB1_ADDR;
    uint16_t patch_a[8 * 4];
    uint16_t patch_b[8 * 4];
    uint16_t patch_c[8 * 4];
    DisplayDiagnostics diag;
    uint32_t ops_before;
    uint32_t errs_before;
    uint32_t aborts_before;
    uint32_t x;
    uint32_t y;
    size_t i;

    /* 1. D-Cache invalidate range: Region 5 no-op, D-Cache off no-op, Region 4 aligned. */
    dcache_inv_calls = 0U;
    display_dcache_invalidate_range((void *)DISPLAY_FB0_ADDR, 64U);
    display_dcache_invalidate_range((void *)DISPLAY_FB1_ADDR, DISPLAY_FB_BYTES);
    assert(dcache_inv_calls == 0U);
    display_dcache_invalidate_range((void *)(uintptr_t)UINT32_C(0xC0100005), 30U);
    assert(dcache_inv_calls == 1U && dcache_inv_last_addr == UINT32_C(0xC0100000) &&
           dcache_inv_last_size == 64);
    test_core.CCR = 0U;
    display_dcache_invalidate_range((void *)(uintptr_t)UINT32_C(0xC0100000), 64U);
    assert(dcache_inv_calls == 1U);
    test_core.CCR = SCB_CCR_DC_Msk;

    /* 2. Region 4 unaligned sub-rect (x=3, y=1, w=17, h=5, stride=64) clean BEFORE / invalidate AFTER. */
    for (i = 0U; i < 64U * 32U; ++i) {
        r4_dst[i] = 0x1082U;
    }
    cache_trace_count = 0U;
    dcache_clean_calls = 0U;
    dcache_inv_calls = 0U;
    display_get_diagnostics(&diag);
    ops_before = diag.dma2d_ops;
    assert(display_dma2d_fill_rgb565(r4_dst + 1U * 64U + 3U, 64U, 17U, 5U,
                                     UINT32_C(0xFF36DCC8), 255U));
    assert(dma2d_last_mode == DMA2D_R2M);
    assert(dcache_clean_calls == 1U && dcache_inv_calls == 1U);
    assert(cache_trace_count == 3U);
    assert(cache_trace[0].kind == CACHE_TRACE_CLEAN &&
           cache_trace[0].addr == UINT32_C(0xC0100080) &&
           cache_trace[0].size == 576);
    assert(cache_trace[1].kind == CACHE_TRACE_DMA2D_START &&
           cache_trace[1].addr == UINT32_C(0xC0100086));
    assert(cache_trace[2].kind == CACHE_TRACE_INV &&
           cache_trace[2].addr == UINT32_C(0xC0100080) &&
           cache_trace[2].size == 576);
    display_get_diagnostics(&diag);
    assert(diag.dma2d_ops == ops_before + 1U && diag.dma2d_errors == 0U);
    assert(r4_dst[1U * 64U + 2U] == 0x1082U);
    assert(r4_dst[1U * 64U + 3U] == sim_pack_rgb565(0x36U, 0xDCU, 0xC8U));
    assert(r4_dst[5U * 64U + 19U] == sim_pack_rgb565(0x36U, 0xDCU, 0xC8U));
    assert(r4_dst[1U * 64U + 20U] == 0x1082U);

    /* 3. Translucent solid fill (opa = 128) uses M2M_BLEND with A8 + REPLACE_ALPHA. */
    for (i = 0U; i < 64U * 32U; ++i) {
        r4_dst[i] = 0x1082U;
    }
    assert(display_dma2d_fill_rgb565(r4_dst + 1U * 64U + 3U, 64U, 17U, 5U,
                                     UINT32_C(0x8036DCC8), 128U));
    assert(dma2d_last_mode == DMA2D_M2M_BLEND);
    assert(r4_dst[1U * 64U + 3U] ==
           sim_blend_rgb888_over_rgb565(0x36U, 0xDCU, 0xC8U, 128U, 0x1082U));
    assert(r4_dst[1U * 64U + 2U] == 0x1082U);

    /* 4. Region 4 ARGB8888 blit cleans src AND dst before DMA2D, invalidates dst after. */
    for (i = 0U; i < 32U * 16U; ++i) {
        r4_src32[i] = UINT32_C(0x80FF4020);
        r4_src16[i] = 0x7E00U;
    }
    for (i = 0U; i < 64U * 32U; ++i) {
        r4_dst[i] = 0x1082U;
    }
    cache_trace_count = 0U;
    assert(display_dma2d_blit_to_rgb565(r4_dst + 1U * 64U + 3U, 64U,
                                        r4_src32, 32U, DISPLAY_DMA2D_FMT_ARGB8888,
                                        17U, 5U, 255U));
    assert(dma2d_last_mode == DMA2D_M2M_BLEND);
    assert(cache_trace_count == 4U);
    assert(cache_trace[0].kind == CACHE_TRACE_CLEAN && cache_trace[0].addr == UINT32_C(0xC0240000));
    assert(cache_trace[1].kind == CACHE_TRACE_CLEAN && cache_trace[1].addr == UINT32_C(0xC0100080));
    assert(cache_trace[2].kind == CACHE_TRACE_DMA2D_START);
    assert(cache_trace[3].kind == CACHE_TRACE_INV && cache_trace[3].addr == UINT32_C(0xC0100080));
    assert(r4_dst[1U * 64U + 3U] ==
           sim_blend_rgb888_over_rgb565(0xFFU, 0x40U, 0x20U, 0x80U, 0x1082U));

    /* 5. Region 5 (0xC0000040) emits 0 cache-maintenance calls for both fill and blit. */
    cache_trace_count = 0U;
    dcache_clean_calls = 0U;
    dcache_inv_calls = 0U;
    assert(display_dma2d_fill_rgb565(r5_dst, 64U, 17U, 5U, UINT32_C(0xFF123456), 255U));
    assert(dcache_clean_calls == 0U && dcache_inv_calls == 0U &&
           cache_trace_count == 1U && cache_trace[0].kind == CACHE_TRACE_DMA2D_START);

    /* 6. DMA2D Transfer Error (DISP_EVT_DMA2D_ERR) aborts, increments dma2d_errors, and falls back in display_flush_ex. */
    for (i = 0U; i < sizeof patch_a / sizeof patch_a[0]; ++i) {
        patch_a[i] = (uint16_t)(0xE100U | (uint16_t)i);
        patch_b[i] = (uint16_t)(0xE200U | (uint16_t)i);
        patch_c[i] = (uint16_t)(0xE300U | (uint16_t)i);
    }
    assert(display_flush_ex(4, 4, 11, 7, patch_a, true));
    display_get_diagnostics(&diag);
    errs_before = diag.dma2d_errors;
    aborts_before = dma2d_abort_calls;
    simulate_dma2d_error = true;
    assert(!display_dma2d_fill_rgb565(r5_dst, 64U, 16U, 4U, UINT32_C(0xFFABCDEF), 255U));
    display_get_diagnostics(&diag);
    assert(diag.dma2d_errors == errs_before + 1U && dma2d_abort_calls == aborts_before + 1U);
    /* display_flush_ex prev_dirty sync hits DMA2D error, aborts, and falls back to CPU memcpy cleanly. */
    assert(display_flush_ex(20, 4, 27, 7, patch_b, true));
    simulate_dma2d_error = false;
    display_get_diagnostics(&diag);
    assert(diag.dma2d_errors == errs_before + 2U && dma2d_abort_calls == aborts_before + 2U);
    {
        const uint16_t *active = (diag.active_fb == 0U) ? fb0 : fb1;
        for (y = 0U; y < 4U; ++y) {
            for (x = 0U; x < 8U; ++x) {
                assert(read_logical_pixel(active, 4U + x, 4U + y) == patch_a[y * 8U + x]);
                assert(read_logical_pixel(active, 20U + x, 4U + y) == patch_b[y * 8U + x]);
            }
        }
    }

    /* 7. DMA2D timeout (OS_TIMEOUT) aborts without writing CR.START=1 back, increments dma2d_errors, and falls back. */
    errs_before = diag.dma2d_errors;
    aborts_before = dma2d_abort_calls;
    dma2d_cr_on_timeout = 0U;
    dma2d_cr_on_clear_flag_after_timeout = UINT32_MAX;
    dma2d_cr_on_abort_entry = UINT32_MAX;
    simulate_dma2d_timeout = true;
    assert(display_flush_ex(36, 4, 43, 7, patch_c, true));
    simulate_dma2d_timeout = false;
    assert((dma2d_cr_on_timeout & (DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE)) ==
           (DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE));
    assert(!dma2d_timeout_observe_clear);
    assert((dma2d_cr_on_clear_flag_after_timeout &
            (DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE)) == 0U);
    assert((dma2d_cr_on_abort_entry &
            (DMA2D_CR_START | DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE)) == 0U);
    display_get_diagnostics(&diag);
    assert(diag.dma2d_errors == errs_before + 1U && dma2d_abort_calls == aborts_before + 1U);
    {
        const uint16_t *active = (diag.active_fb == 0U) ? fb0 : fb1;
        for (y = 0U; y < 4U; ++y) {
            for (x = 0U; x < 8U; ++x) {
                assert(read_logical_pixel(active, 20U + x, 4U + y) == patch_b[y * 8U + x]);
                assert(read_logical_pixel(active, 36U + x, 4U + y) == patch_c[y * 8U + x]);
            }
        }
    }

    /* 8. Recovery after error/timeout: normal completion also clears CR.START during IT disable RMW. */
    assert((test_dma2d.CR & (DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE | DMA2D_CR_START)) == 0U);
    ops_before = diag.dma2d_ops;
    simulate_dma2d_start_still_high_on_done = true;
    assert(display_dma2d_blit_to_rgb565(r4_dst, 64U, r4_src16, 32U,
                                        DISPLAY_DMA2D_FMT_RGB565, 16U, 4U, 255U));
    simulate_dma2d_start_still_high_on_done = false;
    display_get_diagnostics(&diag);
    assert(diag.dma2d_ops == ops_before + 1U);
    assert((test_dma2d.CR & (DMA2D_IT_TC | DMA2D_IT_TE | DMA2D_IT_CE | DMA2D_CR_START)) == 0U);
    assert(r4_dst[0] == 0x7E00U && r4_dst[3U * 64U + 15U] == 0x7E00U);
    assert(display_present_framebuffer(0U));
}

int main(void)
{
    void *framebuffer = VirtualAlloc((void *)0xC0000000U, 8U * 1024U * 1024U,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    size_t capacity;
    DisplayDiagnostics diagnostics;
    assert(framebuffer == (void *)0xC0000000U);
    reset_external_controller();
    assert(!display_backlight_enabled());
    assert(!display_enable_task_sync() && !ltdc_irq_enabled);
    assert(display_framebuffer(0U) == NULL);
    assert(!display_set_alpha(128U) && !display_hud_show(8U, 200U));
    display_set_backlight(true);
    assert(!display_backlight_enabled() && backlight_pin_writes == 0U);
    assert(display_init() && !external_bus_stalled && splash_present_before_backlight);
    check_double_buffer_vsync_and_layers();
    check_dma2d_engine();
    assert(display_backlight_enabled() && backlight_pin_state == GPIO_PIN_SET);
    display_set_backlight(false);
    assert(!display_backlight_enabled() && backlight_pin_state == GPIO_PIN_RESET);
    display_set_backlight(true);
    assert(display_backlight_enabled() && backlight_pin_state == GPIO_PIN_SET);
    {
        uint16_t card[BOOT_SPLASH_COVER_SIZE * BOOT_SPLASH_COVER_SIZE];
        uint16_t spin0[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
        uint16_t spin90[BOOT_SPLASH_VINYL_SIZE * BOOT_SPLASH_VINYL_SIZE];
        boot_splash_render_vinyl(card, BOOT_SPLASH_COVER_SIZE, 45U, true);
        /* Outer corner matches #101B27 (0x10C4), center label ring is cyan-teal, spindle hole is #101B27. */
        assert(card[0] == 0x10C4U);
        assert(card[48U * BOOT_SPLASH_COVER_SIZE + 48U] == 0x10C4U);
        assert(card[48U * BOOT_SPLASH_COVER_SIZE + 56U] != 0x10C4U);
        boot_splash_render_vinyl(spin0, BOOT_SPLASH_VINYL_SIZE, 0U, false);
        boot_splash_render_vinyl(spin90, BOOT_SPLASH_VINYL_SIZE, 90U, false);
        assert(memcmp(spin0, spin90, sizeof spin0) != 0);
    }
    check_running_display();
    assert_sdram_and_framebuffer_regions();
    assert_qspi_region();
    assert(display_font_memory(&capacity) == (const uint8_t *)0x90000000U && capacity == 8388608U);
    assert(!normal_read(0x60000000U) && !normal_read(0x91000000U));
    assert(normal_read(0xC0000000U) && normal_read(0x90000000U));
    check_bkpsram_and_qspi_storage();
    check_qspi_ota_storage();

    /* Also verify cold MPU state when display_init() runs with MPU initially disabled. */
    memset(regions, 0, sizeof regions);
    mpu_enabled = false;
    test_core.CCR = 0U;
    sdram_ready = false;
    qspi_ready = false;
    commands = 0;
    region5_before_region4 = false;
    assert(display_init() && !external_bus_stalled);
    assert(!display_qspi_ota_quiesced());
    dma2d_poll_calls = 0U;
    check_running_display();
    assert(dma2d_poll_calls >= 1U);
    assert_sdram_and_framebuffer_regions();
    assert_qspi_region();

    reset_external_controller();
    touch_startup_ms = 200U;
    assert(display_init());
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.touch_identity == 0x51U);
    check_running_display();
    assert(polling_writes == 1U);

    reset_external_controller();
    touch_startup_ms = 200U;
    first_identity_unstable = true;
    assert(display_init());
    assert(identity_reads == 2U && polling_writes == 1U);
    check_running_display();

    reset_external_controller();
    touch_identity = 0x11U;
    assert(!display_init());
    assert(!display_backlight_enabled());
    backlight_pin_writes = 0U;
    display_set_backlight(false);
    assert(!display_backlight_enabled() && backlight_pin_writes == 0U);
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 3U && diagnostics.touch_identity == 0x11U);
    assert(polling_writes == 0U && identity_reads == 3U);

    reset_external_controller();
    qspi_result = QSPI_ERROR;
    assert(display_init() && !external_bus_stalled);
    assert(display_font_memory(&capacity) == NULL && capacity == 0U);
    assert(!normal_read(0x90000000U));
    assert_sdram_and_framebuffer_regions();
    check_running_display();
    {
        uint32_t w_out = UINT32_C(0xDEADBEEF);
        uint32_t w_in = 0U;
        uint8_t byte = 0U;
        assert(display_bkpsram_write_words(0U, &w_out, 1U) &&
               display_bkpsram_read_words(0U, &w_in, 1U) && w_in == w_out);
        assert(!display_qspi_erase_4k(0x00FFE000U));
        assert(!display_qspi_write(0x00FFE000U, &byte, 1U));
        assert(!display_qspi_read(0x00FFE000U, &byte, 1U));
        display_qspi_set_ota_quiesced(true);
        assert(!display_qspi_ota_erase_4k(DISPLAY_QSPI_OTA_DWL_BASE));
        assert(!display_qspi_ota_write(DISPLAY_QSPI_OTA_DWL_BASE, &byte, 1U));
        assert(!display_qspi_ota_read(DISPLAY_QSPI_OTA_DWL_BASE, &byte, 1U));
        assert(!normal_read(0x90000000U) && !external_bus_stalled);
    }

    reset_external_controller();
    sdram_result = HAL_TIMEOUT;
    memset((void *)0xC0000000U, 0x5AU, 64U);
    assert(!display_init() && !splash_present_before_backlight);
    assert(((const uint8_t *)0xC0000000U)[0] == 0x5AU);
    display_get_diagnostics(&diagnostics);
    assert(diagnostics.stage == 1U && diagnostics.hal_status == HAL_TIMEOUT);
    assert(!normal_read(0xC0000000U));
    assert(dma_region_protected() && !mpu_disabled_while_dcache_active && !dma_region_dropped);
    assert(display_font_memory(&capacity) == NULL && capacity == 0U);
    assert(VirtualFree(framebuffer, 0, MEM_RELEASE));
    puts("PASS: display/touch startup survives reset-state FMC and unavailable QSPI without unsafe speculative access");
    return 0;
}
