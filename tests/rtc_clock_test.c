#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "calendar_time.h"
#include "rtc_clock.h"
#include "stm32f7xx_hal.h"

TestCoreControl test_core;
RCC_TypeDef test_rtc_rcc;
PWR_TypeDef test_rtc_pwr;
RTC_TypeDef test_rtc_regs;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static uint32_t fake_tick;
static uint32_t pwr_clk_enables;
static uint32_t bkup_access_enables;
static uint32_t periph_clk_calls;
static uint32_t hal_rtc_init_calls;
static uint32_t hal_rtc_wait_synchro_calls;
static uint32_t hal_rtc_set_time_calls;
static uint32_t hal_rtc_set_date_calls;
static uint32_t hal_rtc_get_time_calls;
static uint32_t hal_rtc_get_date_calls;
static bool time_read_pending_date;
static bool fake_lse_fail;
static bool fake_lsi_fail;
static uint32_t lse_ready_polls;
static uint32_t lsi_ready_polls;
static uint32_t lse_poll_count;
static uint32_t lsi_poll_count;
static RTC_InitTypeDef last_init_cfg;
static RTC_TimeTypeDef hw_time;
static RTC_DateTypeDef hw_date;
static HAL_StatusTypeDef forced_init_status = HAL_OK;
static HAL_StatusTypeDef forced_set_time_status = HAL_OK;
static HAL_StatusTypeDef forced_set_date_status = HAL_OK;

void test_rtc_pwr_clk_enable(void)
{
    pwr_clk_enables++;
}

uint32_t HAL_GetTick(void)
{
    fake_tick += 25U;
    if ((test_rtc_rcc.BDCR & RCC_BDCR_LSEON) != 0U && !fake_lse_fail) {
        lse_poll_count++;
        if (lse_poll_count >= lse_ready_polls) {
            test_rtc_rcc.BDCR |= RCC_BDCR_LSERDY;
        }
    }
    if ((test_rtc_rcc.CSR & RCC_CSR_LSION) != 0U && !fake_lsi_fail) {
        lsi_poll_count++;
        if (lsi_poll_count >= lsi_ready_polls) {
            test_rtc_rcc.CSR |= RCC_CSR_LSIRDY;
        }
    }
    return fake_tick;
}

void HAL_PWR_EnableBkUpAccess(void)
{
    assert(pwr_clk_enables > 0U);
    bkup_access_enables++;
    test_rtc_pwr.CR1 |= PWR_CR1_DBP;
}

HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *PeriphClkInit)
{
    assert(PeriphClkInit != NULL);
    assert((PeriphClkInit->PeriphClockSelection & RCC_PERIPHCLK_RTC) == RCC_PERIPHCLK_RTC);
    assert((test_rtc_pwr.CR1 & PWR_CR1_DBP) != 0U);
    periph_clk_calls++;
    test_rtc_rcc.BDCR &= ~RCC_BDCR_RTCSEL;
    test_rtc_rcc.BDCR |= (PeriphClkInit->RTCClockSelection & RCC_BDCR_RTCSEL);
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_Init(RTC_HandleTypeDef *hrtc)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert((test_rtc_rcc.BDCR & RCC_BDCR_RTCEN) != 0U);
    hal_rtc_init_calls++;
    last_init_cfg = hrtc->Init;
    if (forced_init_status != HAL_OK) {
        hrtc->State = HAL_RTC_STATE_ERROR;
        return forced_init_status;
    }
    hrtc->State = HAL_RTC_STATE_READY;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_WaitForSynchro(RTC_HandleTypeDef *hrtc)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    hal_rtc_wait_synchro_calls++;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_SetTime(RTC_HandleTypeDef *hrtc, RTC_TimeTypeDef *sTime, uint32_t Format)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert(sTime != NULL && Format == RTC_FORMAT_BIN);
    assert(test_primask == 0U);
    hal_rtc_set_time_calls++;
    if (forced_set_time_status != HAL_OK) {
        return forced_set_time_status;
    }
    hw_time = *sTime;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_SetDate(RTC_HandleTypeDef *hrtc, RTC_DateTypeDef *sDate, uint32_t Format)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert(sDate != NULL && Format == RTC_FORMAT_BIN);
    assert(test_primask == 0U);
    assert(sDate->WeekDay >= RTC_WEEKDAY_MONDAY && sDate->WeekDay <= RTC_WEEKDAY_SUNDAY);
    hal_rtc_set_date_calls++;
    if (forced_set_date_status != HAL_OK) {
        return forced_set_date_status;
    }
    hw_date = *sDate;
    test_rtc_regs.ISR |= RTC_FLAG_INITS;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_GetTime(RTC_HandleTypeDef *hrtc, RTC_TimeTypeDef *sTime, uint32_t Format)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert(sTime != NULL && Format == RTC_FORMAT_BIN);
    assert(test_primask == 1U);
    assert(!time_read_pending_date);
    time_read_pending_date = true;
    hal_rtc_get_time_calls++;
    *sTime = hw_time;
    return HAL_OK;
}

HAL_StatusTypeDef HAL_RTC_GetDate(RTC_HandleTypeDef *hrtc, RTC_DateTypeDef *sDate, uint32_t Format)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert(sDate != NULL && Format == RTC_FORMAT_BIN);
    assert(test_primask == 1U);
    assert(time_read_pending_date);
    time_read_pending_date = false;
    hal_rtc_get_date_calls++;
    *sDate = hw_date;
    return HAL_OK;
}

void HAL_RTCEx_BKUPWrite(RTC_HandleTypeDef *hrtc, uint32_t BackupRegister, uint32_t Data)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert((test_rtc_pwr.CR1 & PWR_CR1_DBP) != 0U);
    assert(BackupRegister < RTC_BKP_NUMBER);
    ((volatile uint32_t *)&hrtc->Instance->BKP0R)[BackupRegister] = Data;
}

uint32_t HAL_RTCEx_BKUPRead(RTC_HandleTypeDef *hrtc, uint32_t BackupRegister)
{
    assert(hrtc != NULL && hrtc->Instance == RTC);
    assert(BackupRegister < RTC_BKP_NUMBER);
    return ((volatile uint32_t *)&hrtc->Instance->BKP0R)[BackupRegister];
}

static void reset_hal_fakes(void)
{
    memset(&test_core, 0, sizeof test_core);
    memset(&test_rtc_rcc, 0, sizeof test_rtc_rcc);
    memset(&test_rtc_pwr, 0, sizeof test_rtc_pwr);
    memset(&test_rtc_regs, 0, sizeof test_rtc_regs);
    memset(&last_init_cfg, 0, sizeof last_init_cfg);
    memset(&hw_time, 0, sizeof hw_time);
    memset(&hw_date, 0, sizeof hw_date);
    test_primask = 0U;
    test_ipsr = 0U;
    test_basepri = 0U;
    test_faultmask = 0U;
    fake_tick = 1000U;
    pwr_clk_enables = 0U;
    bkup_access_enables = 0U;
    periph_clk_calls = 0U;
    hal_rtc_init_calls = 0U;
    hal_rtc_wait_synchro_calls = 0U;
    hal_rtc_set_time_calls = 0U;
    hal_rtc_set_date_calls = 0U;
    hal_rtc_get_time_calls = 0U;
    hal_rtc_get_date_calls = 0U;
    time_read_pending_date = false;
    fake_lse_fail = false;
    fake_lsi_fail = false;
    lse_ready_polls = 2U;
    lsi_ready_polls = 1U;
    lse_poll_count = 0U;
    lsi_poll_count = 0U;
    forced_init_status = HAL_OK;
    forced_set_time_status = HAL_OK;
    forced_set_date_status = HAL_OK;
}

static void test_calendar_exactness(void)
{
    RtcDateTime dt;
    uint32_t epoch = 0U;

    /* 2000-01-01 00:00:00 UTC -> Sat (6), epoch 946684800 */
    assert(calendar_utc_to_datetime(946684800U, &dt));
    assert(dt.year == 2000U && dt.month == 1U && dt.day == 1U);
    assert(dt.hour == 0U && dt.minute == 0U && dt.second == 0U);
    assert(dt.weekday == 6U);
    assert(strcmp(calendar_weekday_short(dt.weekday), "Sat") == 0);
    assert(calendar_datetime_to_utc(&dt, &epoch));
    assert(epoch == 946684800U);

    /* 2024-02-29 23:59:59 UTC -> Thu (4), leap day */
    memset(&dt, 0, sizeof dt);
    dt.year = 2024U;
    dt.month = 2U;
    dt.day = 29U;
    dt.hour = 23U;
    dt.minute = 59U;
    dt.second = 59U;
    assert(calendar_datetime_to_utc(&dt, &epoch));
    assert(epoch == 1709251199U);
    assert(calendar_utc_to_datetime(epoch, &dt));
    assert(dt.year == 2024U && dt.month == 2U && dt.day == 29U);
    assert(dt.hour == 23U && dt.minute == 59U && dt.second == 59U);
    assert(dt.weekday == 4U);
    assert(strcmp(calendar_weekday_short(dt.weekday), "Thu") == 0);

    /* 2026-12-22 12:15:00 UTC -> Tue (2) */
    memset(&dt, 0, sizeof dt);
    dt.year = 2026U;
    dt.month = 12U;
    dt.day = 22U;
    dt.hour = 12U;
    dt.minute = 15U;
    dt.second = 0U;
    assert(calendar_datetime_to_utc(&dt, &epoch));
    assert(epoch == 1797941700U);
    assert(calendar_utc_to_datetime(epoch, &dt));
    assert(dt.year == 2026U && dt.month == 12U && dt.day == 22U);
    assert(dt.hour == 12U && dt.minute == 15U && dt.second == 0U);
    assert(dt.weekday == 2U);
    assert(strcmp(calendar_weekday_short(dt.weekday), "Tue") == 0);

    /* 2099-12-31 23:59:59 UTC -> Thu (4) */
    memset(&dt, 0, sizeof dt);
    dt.year = 2099U;
    dt.month = 12U;
    dt.day = 31U;
    dt.hour = 23U;
    dt.minute = 59U;
    dt.second = 59U;
    assert(calendar_datetime_to_utc(&dt, &epoch));
    assert(epoch == 4102444799U);
    assert(calendar_utc_to_datetime(epoch, &dt));
    assert(dt.year == 2099U && dt.month == 12U && dt.day == 31U);
    assert(dt.hour == 23U && dt.minute == 59U && dt.second == 59U);
    assert(dt.weekday == 4U);

    /* Invalid dates and boundaries rejected */
    assert(!calendar_utc_to_datetime(946684799U, &dt));
    assert(!calendar_utc_to_datetime(4102444800U, &dt));
    assert(!calendar_utc_to_datetime(946684800U, NULL));
    assert(!calendar_datetime_to_utc(NULL, &epoch));
    assert(!calendar_datetime_to_utc(&dt, NULL));

    dt = (RtcDateTime){2025U, 2U, 29U, 0U, 0U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2026U, 13U, 1U, 0U, 0U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2026U, 1U, 1U, 24U, 0U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){1999U, 12U, 31U, 23U, 59U, 59U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2100U, 1U, 1U, 0U, 0U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2026U, 4U, 31U, 0U, 0U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2026U, 1U, 1U, 0U, 60U, 0U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));
    dt = (RtcDateTime){2026U, 1U, 1U, 0U, 0U, 60U, 0U};
    assert(!calendar_datetime_to_utc(&dt, &epoch));

    assert(strcmp(calendar_weekday_short(0U), "Sun") == 0);
    assert(strcmp(calendar_weekday_short(1U), "Mon") == 0);
    assert(strcmp(calendar_weekday_short(3U), "Wed") == 0);
    assert(strcmp(calendar_weekday_short(5U), "Fri") == 0);
    assert(strcmp(calendar_weekday_short(7U), "---") == 0);
}

static void test_timezone_rollovers(void)
{
    RtcDateTime utc_dt;
    RtcDateTime local_dt;
    uint32_t utc_epoch = 0U;
    uint32_t round_trip = 0U;

    /* 2026-12-31 23:30:00 UTC at +480 (UTC+8) -> 2027-01-01 07:30:00 Fri (5) */
    utc_dt = (RtcDateTime){2026U, 12U, 31U, 23U, 30U, 0U, 0U};
    assert(calendar_datetime_to_utc(&utc_dt, &utc_epoch));
    assert(calendar_utc_to_local(utc_epoch, 480, &local_dt));
    assert(local_dt.year == 2027U && local_dt.month == 1U && local_dt.day == 1U);
    assert(local_dt.hour == 7U && local_dt.minute == 30U && local_dt.second == 0U);
    assert(local_dt.weekday == 5U);
    assert(calendar_local_to_utc(&local_dt, 480, &round_trip));
    assert(round_trip == utc_epoch);

    /* 2026-01-01 01:00:00 UTC at -300 (UTC-5) -> 2025-12-31 20:00:00 Wed (3) */
    utc_dt = (RtcDateTime){2026U, 1U, 1U, 1U, 0U, 0U, 0U};
    assert(calendar_datetime_to_utc(&utc_dt, &utc_epoch));
    assert(calendar_utc_to_local(utc_epoch, -300, &local_dt));
    assert(local_dt.year == 2025U && local_dt.month == 12U && local_dt.day == 31U);
    assert(local_dt.hour == 20U && local_dt.minute == 0U && local_dt.second == 0U);
    assert(local_dt.weekday == 3U);
    assert(calendar_local_to_utc(&local_dt, -300, &round_trip));
    assert(round_trip == utc_epoch);

    /* Half-hour TZ +330 (UTC+5:30) across midnight */
    utc_dt = (RtcDateTime){2026U, 12U, 22U, 19U, 0U, 0U, 0U};
    assert(calendar_datetime_to_utc(&utc_dt, &utc_epoch));
    assert(calendar_utc_to_local(utc_epoch, 330, &local_dt));
    assert(local_dt.year == 2026U && local_dt.month == 12U && local_dt.day == 23U);
    assert(local_dt.hour == 0U && local_dt.minute == 30U && local_dt.second == 0U);
    assert(local_dt.weekday == 3U);
    assert(calendar_local_to_utc(&local_dt, 330, &round_trip));
    assert(round_trip == utc_epoch);

    /* Leap-day rollover: 2024-03-01 01:00:00 UTC at -300 -> 2024-02-29 20:00:00 Thu (4) */
    utc_dt = (RtcDateTime){2024U, 3U, 1U, 1U, 0U, 0U, 0U};
    assert(calendar_datetime_to_utc(&utc_dt, &utc_epoch));
    assert(calendar_utc_to_local(utc_epoch, -300, &local_dt));
    assert(local_dt.year == 2024U && local_dt.month == 2U && local_dt.day == 29U);
    assert(local_dt.hour == 20U && local_dt.minute == 0U && local_dt.second == 0U);
    assert(local_dt.weekday == 4U);

    /* Out-of-range TZ offsets rejected */
    assert(!calendar_utc_to_local(utc_epoch, -721, &local_dt));
    assert(!calendar_utc_to_local(utc_epoch, 841, &local_dt));
    assert(!calendar_local_to_utc(&local_dt, -721, &round_trip));
    assert(!calendar_local_to_utc(&local_dt, 841, &round_trip));
    assert(calendar_utc_to_local(utc_epoch, RTC_CLOCK_TZ_MIN_OFFSET, &local_dt));
    assert(calendar_utc_to_local(utc_epoch, RTC_CLOCK_TZ_MAX_OFFSET, &local_dt));

    /* Local time shifting out of 2000..2099 rejected */
    assert(!calendar_utc_to_local(946684800U, -300, &local_dt));
    assert(!calendar_utc_to_local(4102444799U, 480, &local_dt));
}

static void test_cold_boot_lse_and_set_get(void)
{
    RtcClockDiagnostics diag;
    uint32_t got_epoch = 0U;

    reset_hal_fakes();
    assert(rtc_clock_init());
    assert(pwr_clk_enables > 0U);
    assert(bkup_access_enables > 0U);
    assert(hal_rtc_init_calls == 1U);
    assert(last_init_cfg.HourFormat == RTC_HOURFORMAT_24);
    assert(last_init_cfg.AsynchPrediv == 127U);
    assert(last_init_cfg.SynchPrediv == 255U);
    assert((test_rtc_rcc.BDCR & RCC_BDCR_RTCSEL) == RCC_RTCCLKSOURCE_LSE);
    assert((test_rtc_rcc.BDCR & RCC_BDCR_RTCEN) != 0U);
    assert(!rtc_clock_is_valid());
    assert(!rtc_clock_get_utc(&got_epoch));

    rtc_clock_get_diagnostics(&diag);
    assert(diag.ready);
    assert(!diag.valid);
    assert(diag.osc == RTC_OSC_LSE);
    assert(diag.time_source == RTC_TIME_SRC_NONE);
    assert(diag.set_count == 0U);
    assert(diag.hal_status == (uint32_t)HAL_OK);
    assert(strcmp(rtc_clock_osc_name(diag.osc), "LSE") == 0);
    assert(strcmp(rtc_clock_source_name(diag.time_source), "NONE") == 0);

    /* Reject invalid set arguments */
    assert(!rtc_clock_set_utc(946684799U, RTC_TIME_SRC_SNTP));
    assert(!rtc_clock_set_utc(1797941700U, RTC_TIME_SRC_NONE));

    /* Set 2026-12-22 12:15:00 Tue (1797941700) via SNTP */
    assert(rtc_clock_set_utc(1797941700U, RTC_TIME_SRC_SNTP));
    assert(test_rtc_regs.BKP0R == 0x53595231U);
    assert(test_rtc_regs.BKP1R == (uint32_t)RTC_TIME_SRC_SNTP);
    assert(hw_date.WeekDay == RTC_WEEKDAY_TUESDAY);
    assert(rtc_clock_is_valid());

    assert(rtc_clock_get_utc(&got_epoch));
    assert(got_epoch == 1797941700U);
    assert(hal_rtc_get_time_calls == 1U);
    assert(hal_rtc_get_date_calls == 1U);
    assert(!time_read_pending_date);
    assert(test_primask == 0U);

    /* Check Sunday conversion (0 <-> RTC_WEEKDAY_SUNDAY 7): 2026-12-20 10:00:00 = 1797760800 */
    assert(rtc_clock_set_utc(1797760800U, RTC_TIME_SRC_MANUAL));
    assert(hw_date.WeekDay == RTC_WEEKDAY_SUNDAY);
    assert(rtc_clock_get_utc(&got_epoch));
    assert(got_epoch == 1797760800U);

    rtc_clock_get_diagnostics(&diag);
    assert(diag.valid);
    assert(diag.time_source == RTC_TIME_SRC_MANUAL);
    assert(diag.set_count == 2U);
    assert(strcmp(rtc_clock_source_name(RTC_TIME_SRC_SNTP), "SNTP") == 0);
    assert(strcmp(rtc_clock_source_name(RTC_TIME_SRC_MANUAL), "MANUAL") == 0);
}

static void test_warm_reboot_preserves_calendar(void)
{
    RtcClockDiagnostics diag;
    uint32_t got_epoch = 0U;

    reset_hal_fakes();
    test_rtc_rcc.BDCR = RCC_BDCR_RTCEN | RCC_RTCCLKSOURCE_LSE | RCC_BDCR_LSEON | RCC_BDCR_LSERDY;
    test_rtc_regs.BKP0R = 0x53595231U;
    test_rtc_regs.BKP1R = (uint32_t)RTC_TIME_SRC_MANUAL;
    test_rtc_regs.ISR = RTC_FLAG_INITS | RTC_FLAG_RSF;
    hw_date.Year = 26U;
    hw_date.Month = 12U;
    hw_date.Date = 22U;
    hw_date.WeekDay = RTC_WEEKDAY_TUESDAY;
    hw_time.Hours = 12U;
    hw_time.Minutes = 15U;
    hw_time.Seconds = 0U;

    assert(rtc_clock_init());
    assert(hal_rtc_init_calls == 0U);
    assert(hal_rtc_set_time_calls == 0U);
    assert(hal_rtc_set_date_calls == 0U);
    assert(rtc_clock_is_valid());

    rtc_clock_get_diagnostics(&diag);
    assert(diag.ready);
    assert(diag.valid);
    assert(diag.osc == RTC_OSC_LSE);
    assert(diag.time_source == RTC_TIME_SRC_MANUAL);

    assert(rtc_clock_get_utc(&got_epoch));
    assert(got_epoch == 1797941700U);
}

static void test_lse_timeout_fallback_to_lsi(void)
{
    RtcClockDiagnostics diag;

    reset_hal_fakes();
    fake_lse_fail = true;
    assert(rtc_clock_init());
    assert((test_rtc_rcc.BDCR & RCC_BDCR_LSEON) == 0U);
    assert((test_rtc_rcc.BDCR & RCC_BDCR_RTCSEL) == RCC_RTCCLKSOURCE_LSI);
    assert((test_rtc_rcc.BDCR & RCC_BDCR_RTCEN) != 0U);
    assert(hal_rtc_init_calls == 1U);
    assert(last_init_cfg.AsynchPrediv == 127U);
    assert(last_init_cfg.SynchPrediv == 249U);

    rtc_clock_get_diagnostics(&diag);
    assert(diag.ready);
    assert(!diag.valid);
    assert(diag.osc == RTC_OSC_LSI);
    assert(strcmp(rtc_clock_osc_name(diag.osc), "LSI") == 0);

    /* Both LSE and LSI fail -> non-blocking failure */
    reset_hal_fakes();
    fake_lse_fail = true;
    fake_lsi_fail = true;
    assert(!rtc_clock_init());
    rtc_clock_get_diagnostics(&diag);
    assert(!diag.ready);
    assert(!diag.valid);
    assert(diag.osc == RTC_OSC_NONE);
    assert(strcmp(rtc_clock_osc_name(diag.osc), "NONE") == 0);
}

int main(void)
{
    test_calendar_exactness();
    test_timezone_rollovers();
    test_cold_boot_lse_and_set_get();
    test_warm_reboot_preserves_calendar();
    test_lse_timeout_fallback_to_lsi();
    printf("PASS: rtc-clock\n");
    return 0;
}
