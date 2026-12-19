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
#include "player_ui.h"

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
    if (printf("[boot] SY-RTOS MP3 player uart=%lu 8N1 no-FPU fw=%s sec=%u\r\n",
               115200UL, app_version_string(), (unsigned)app_version_security_counter()) < 0) {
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
    os_init();
    if (!console_enable_task_tx() || !control_bus_enable_task_locking() ||
        !display_enable_task_sync() || !player_init(NULL)) {
        board_fail_stop(2U);
    }
    if (!os_create_task(player_audio_task, "audio", NULL, 0U) ||
        !os_create_task(player_reader_task, "reader", NULL, 1U) ||
        !os_create_task(status_report_task, "status", NULL, 2U) ||
        !os_create_task(player_ui_task, "ui", NULL, 3U)) {
        board_fail_stop(3U);
    }
    os_start();
    board_fail_stop(4U);
}
