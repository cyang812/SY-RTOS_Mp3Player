#include "app_version.h"
#include "board.h"
#include "os.h"
#include "player_config.h"
#include "player.h"
#include "console.h"
#include <stdio.h>
#include "status_report.h"
#include "control_bus.h"
#include "display.h"
#include "net_service.h"
#include "player_ui.h"
#include "rtc_clock.h"

int main(void)
{
    DisplayDiagnostics display;
    ControlBusDiagnostics bus;
    bool display_ready;
    if (!board_init()) {
        board_fail_stop(1U);
    }
    if (!console_init()) {
        board_fail_stop(5U);
    }
    if (printf("[boot] SY-RTOS MP3 player uart=%lu 8N1 no-FPU fw=%s sec=%u built=\"%s\" host=%s\r\n",
               115200UL, app_version_string(), (unsigned)app_version_security_counter(),
               app_build_timestamp(), app_build_host()) < 0) {
        board_fail_stop(6U);
    }
    if (printf("[boot] display begin\r\n") < 0) {
        board_fail_stop(6U);
    }
    display_ready = display_init();
    display_get_diagnostics(&display);
    control_bus_get_diagnostics(&bus);
    if (printf("[boot] display=%s stage=%lu hal=%lu qspi=%lu touch_id=0x%02lx bus=%u/%lu/%lu/0x%lx\r\n",
               display_ready ? "ready" : "failed",
               (unsigned long)display.stage, (unsigned long)display.hal_status,
               (unsigned long)display.qspi_error, (unsigned long)display.touch_identity,
               (unsigned int)bus.fault,
               (unsigned long)bus.failures, (unsigned long)bus.hal_status,
               (unsigned long)bus.hal_error) < 0) {
        board_fail_stop(6U);
    }
    if (!display_ready) {
        board_fail_stop(8U);
    }
    {
        RtcClockDiagnostics rtc_diag;
        (void)rtc_clock_init();
        rtc_clock_get_diagnostics(&rtc_diag);
        if (printf("[boot] rtc=%s valid=%u\r\n",
                   rtc_clock_osc_name(rtc_diag.osc),
                   rtc_diag.valid ? 1U : 0U) < 0) {
            board_fail_stop(6U);
        }
    }
    {
        bool eth_ready = net_service_init();
        NetServiceDiagnostics net;
        net_service_get_diagnostics(&net);
        if (printf("[boot] eth=%s mac=%02x:%02x:%02x:%02x:%02x:%02x\r\n",
                   eth_ready ? "ready" : "failed",
                   (unsigned)net.mac[0], (unsigned)net.mac[1], (unsigned)net.mac[2],
                   (unsigned)net.mac[3], (unsigned)net.mac[4], (unsigned)net.mac[5]) < 0) {
            board_fail_stop(6U);
        }
    }
    os_init();
    if (!console_enable_task_tx() || !control_bus_enable_task_locking() ||
        !display_enable_task_sync() || !player_init(NULL)) {
        board_fail_stop(2U);
    }
    (void)net_service_enable_task_sync();
    if (!os_create_task(player_audio_task, "audio", NULL, 0U) ||
        !os_create_task(player_reader_task, "reader", NULL, 1U) ||
        !os_create_task(status_report_task, "status", NULL, 2U) ||
        !os_create_task(player_ui_task, "ui", NULL, 3U)) {
        board_fail_stop(3U);
    }
    os_start();
    board_fail_stop(4U);
}
