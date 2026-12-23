#include "rtc_clock.h"
#include <stddef.h>
#include "stm32f7xx_hal.h"

#define RTC_CLOCK_BKP_MAGIC 0x53595231U /* "SYR1" */
#define RTC_LSE_WAIT_TIMEOUT_MS 500U
#define RTC_LSI_WAIT_TIMEOUT_MS 100U
#define RTC_ASYNCH_PREDIV 127U
#define RTC_LSE_SYNCH_PREDIV 255U
#define RTC_LSI_SYNCH_PREDIV 249U

static RTC_HandleTypeDef hrtc;
static RtcClockDiagnostics diag;

static bool valid_time_source(RtcTimeSource src)
{
    return src == RTC_TIME_SRC_SNTP || src == RTC_TIME_SRC_MANUAL;
}

static RtcTimeSource decode_time_source(uint32_t raw)
{
    if (raw == (uint32_t)RTC_TIME_SRC_SNTP) {
        return RTC_TIME_SRC_SNTP;
    }
    if (raw == (uint32_t)RTC_TIME_SRC_MANUAL) {
        return RTC_TIME_SRC_MANUAL;
    }
    return RTC_TIME_SRC_NONE;
}

static void set_diag_state(bool ready,
                           bool valid,
                           RtcOscSource osc,
                           RtcTimeSource time_source,
                           uint32_t set_count,
                           uint32_t hal_status)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    diag.ready = ready;
    diag.valid = valid;
    diag.osc = osc;
    diag.time_source = time_source;
    diag.set_count = set_count;
    diag.hal_status = hal_status;
    __set_PRIMASK(mask);
}

static void configure_rtc_handle(uint32_t synch_prediv)
{
    hrtc.Instance = RTC;
    hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
    hrtc.Init.AsynchPrediv = RTC_ASYNCH_PREDIV;
    hrtc.Init.SynchPrediv = synch_prediv;
    hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
    hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
    hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;
}

static bool wait_lse_ready(void)
{
    uint32_t start;

    if ((RCC->BDCR & RCC_BDCR_LSEON) == 0U) {
        __HAL_RCC_LSE_CONFIG(RCC_LSE_ON);
    }
    start = HAL_GetTick();
    while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == 0U) {
        if ((uint32_t)(HAL_GetTick() - start) >= RTC_LSE_WAIT_TIMEOUT_MS) {
            break;
        }
    }
    return __HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) != 0U;
}

static bool wait_lsi_ready(void)
{
    uint32_t start;

    __HAL_RCC_LSI_ENABLE();
    start = HAL_GetTick();
    while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) == 0U) {
        if ((uint32_t)(HAL_GetTick() - start) >= RTC_LSI_WAIT_TIMEOUT_MS) {
            break;
        }
    }
    return __HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) != 0U;
}

bool rtc_clock_init(void)
{
    uint32_t bdcr;
    uint32_t rtc_sel;
    uint32_t synch_prediv;
    uint32_t target_clk_sel;
    RtcOscSource osc;
    RCC_PeriphCLKInitTypeDef periph_clk = {0};
    HAL_StatusTypeDef status;

    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    hrtc.Instance = RTC;
    bdcr = RCC->BDCR;
    rtc_sel = (bdcr & RCC_BDCR_RTCSEL);

    /* Warm reboot: backup domain already holds valid calendar and clock config. */
    if ((bdcr & RCC_BDCR_RTCEN) != 0U &&
        HAL_RTCEx_BKUPRead(&hrtc, RTC_BKP_DR0) == RTC_CLOCK_BKP_MAGIC &&
        (rtc_sel == RCC_RTCCLKSOURCE_LSE || rtc_sel == RCC_RTCCLKSOURCE_LSI)) {
        RtcTimeSource warm_src = decode_time_source(HAL_RTCEx_BKUPRead(&hrtc, RTC_BKP_DR1));

        osc = (rtc_sel == RCC_RTCCLKSOURCE_LSI) ? RTC_OSC_LSI : RTC_OSC_LSE;
        synch_prediv = (osc == RTC_OSC_LSI) ? RTC_LSI_SYNCH_PREDIV : RTC_LSE_SYNCH_PREDIV;
        if (osc == RTC_OSC_LSI && __HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) == 0U) {
            if (!wait_lsi_ready()) {
                set_diag_state(false, false, RTC_OSC_NONE, RTC_TIME_SRC_NONE, 0U, (uint32_t)HAL_TIMEOUT);
                return false;
            }
        } else if (osc == RTC_OSC_LSE && __HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == 0U) {
            if (!wait_lse_ready()) {
                set_diag_state(false, false, RTC_OSC_NONE, RTC_TIME_SRC_NONE, 0U, (uint32_t)HAL_TIMEOUT);
                return false;
            }
        }

        configure_rtc_handle(synch_prediv);
        hrtc.Lock = HAL_UNLOCKED;
        hrtc.State = HAL_RTC_STATE_READY;
        __HAL_RTC_WRITEPROTECTION_DISABLE(&hrtc);
        status = HAL_RTC_WaitForSynchro(&hrtc);
        __HAL_RTC_WRITEPROTECTION_ENABLE(&hrtc);
        if (status != HAL_OK) {
            set_diag_state(false, false, osc, RTC_TIME_SRC_NONE, 0U, (uint32_t)status);
            return false;
        }
        set_diag_state(true, valid_time_source(warm_src), osc, warm_src, 0U, (uint32_t)HAL_OK);
        return true;
    }

    /* Cold boot: try LSE first (bounded 500 ms), then fall back to LSI (100 ms). */
    if (wait_lse_ready()) {
        osc = RTC_OSC_LSE;
        synch_prediv = RTC_LSE_SYNCH_PREDIV;
        target_clk_sel = RCC_RTCCLKSOURCE_LSE;
    } else {
        __HAL_RCC_LSE_CONFIG(RCC_LSE_OFF);
        if (wait_lsi_ready()) {
            osc = RTC_OSC_LSI;
            synch_prediv = RTC_LSI_SYNCH_PREDIV;
            target_clk_sel = RCC_RTCCLKSOURCE_LSI;
        } else {
            set_diag_state(false, false, RTC_OSC_NONE, RTC_TIME_SRC_NONE, 0U, (uint32_t)HAL_TIMEOUT);
            return false;
        }
    }

    periph_clk.PeriphClockSelection = RCC_PERIPHCLK_RTC;
    periph_clk.RTCClockSelection = target_clk_sel;
    status = HAL_RCCEx_PeriphCLKConfig(&periph_clk);
    if (status != HAL_OK) {
        set_diag_state(false, false, osc, RTC_TIME_SRC_NONE, 0U, (uint32_t)status);
        return false;
    }
    __HAL_RCC_RTC_ENABLE();

    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR0, 0U);
    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR1, (uint32_t)RTC_TIME_SRC_NONE);

    configure_rtc_handle(synch_prediv);
    hrtc.State = HAL_RTC_STATE_RESET;
    status = HAL_RTC_Init(&hrtc);
    if (status != HAL_OK) {
        set_diag_state(false, false, osc, RTC_TIME_SRC_NONE, 0U, (uint32_t)status);
        return false;
    }

    set_diag_state(true, false, osc, RTC_TIME_SRC_NONE, 0U, (uint32_t)HAL_OK);
    return true;
}

bool rtc_clock_is_valid(void)
{
    bool valid;
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    valid = diag.ready && diag.valid;
    __set_PRIMASK(mask);
    return valid;
}

bool rtc_clock_set_utc(uint32_t utc_epoch, RtcTimeSource src)
{
    RtcDateTime dt;
    RTC_TimeTypeDef time = {0};
    RTC_DateTypeDef date = {0};
    HAL_StatusTypeDef status;
    uint32_t mask;

    if (!diag.ready || !valid_time_source(src)) {
        return false;
    }
    if (!calendar_utc_to_datetime(utc_epoch, &dt)) {
        return false;
    }

    time.Hours = dt.hour;
    time.Minutes = dt.minute;
    time.Seconds = dt.second;
    time.TimeFormat = RTC_HOURFORMAT12_AM;
    time.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
    time.StoreOperation = RTC_STOREOPERATION_RESET;

    date.Year = (uint8_t)(dt.year - 2000U);
    date.Month = dt.month;
    date.Date = dt.day;
    date.WeekDay = (dt.weekday == 0U) ? RTC_WEEKDAY_SUNDAY : dt.weekday;

    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();

    status = HAL_RTC_SetTime(&hrtc, &time, RTC_FORMAT_BIN);
    if (status == HAL_OK) {
        status = HAL_RTC_SetDate(&hrtc, &date, RTC_FORMAT_BIN);
    }
    if (status != HAL_OK) {
        mask = __get_PRIMASK();
        __disable_irq();
        diag.hal_status = (uint32_t)status;
        __set_PRIMASK(mask);
        return false;
    }

    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR1, (uint32_t)src);
    HAL_RTCEx_BKUPWrite(&hrtc, RTC_BKP_DR0, RTC_CLOCK_BKP_MAGIC);

    mask = __get_PRIMASK();
    __disable_irq();
    diag.valid = true;
    diag.time_source = src;
    diag.set_count++;
    diag.hal_status = (uint32_t)HAL_OK;
    __set_PRIMASK(mask);
    return true;
}

bool rtc_clock_get_utc(uint32_t *utc_epoch_out)
{
    RTC_TimeTypeDef time = {0};
    RTC_DateTypeDef date = {0};
    RtcDateTime dt;
    HAL_StatusTypeDef st_time;
    HAL_StatusTypeDef st_date;
    uint32_t mask;
    bool ready;
    bool valid;

    if (utc_epoch_out == NULL) {
        return false;
    }

    mask = __get_PRIMASK();
    __disable_irq();
    ready = diag.ready;
    valid = diag.valid;
    if (ready && valid) {
        /* Always read Time then Date together to unlock shadow registers. */
        st_time = HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BIN);
        st_date = HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BIN);
    } else {
        st_time = HAL_ERROR;
        st_date = HAL_ERROR;
    }
    __set_PRIMASK(mask);

    if (!ready || !valid || st_time != HAL_OK || st_date != HAL_OK) {
        return false;
    }

    dt.year = (uint16_t)(2000U + date.Year);
    dt.month = date.Month;
    dt.day = date.Date;
    dt.hour = time.Hours;
    dt.minute = time.Minutes;
    dt.second = time.Seconds;
    dt.weekday = (date.WeekDay == RTC_WEEKDAY_SUNDAY) ? 0U : date.WeekDay;

    return calendar_datetime_to_utc(&dt, utc_epoch_out);
}

void rtc_clock_get_diagnostics(RtcClockDiagnostics *out)
{
    uint32_t mask;

    if (out == NULL) {
        return;
    }
    mask = __get_PRIMASK();
    __disable_irq();
    *out = diag;
    __set_PRIMASK(mask);
}

const char *rtc_clock_osc_name(RtcOscSource osc)
{
    switch (osc) {
    case RTC_OSC_NONE:
        return "NONE";
    case RTC_OSC_LSE:
        return "LSE";
    case RTC_OSC_LSI:
        return "LSI";
    default:
        return "UNKNOWN";
    }
}

const char *rtc_clock_source_name(RtcTimeSource src)
{
    switch (src) {
    case RTC_TIME_SRC_NONE:
        return "NONE";
    case RTC_TIME_SRC_SNTP:
        return "SNTP";
    case RTC_TIME_SRC_MANUAL:
        return "MANUAL";
    default:
        return "UNKNOWN";
    }
}
