#include "board.h"
#include "os.h"
#include "player_config.h"
#include "player.h"
#include "console.h"
#include <stdio.h>
#include "status_report.h"

int main(void)
{
    if (!board_init()) {
        board_fail_stop(1U);
    }
    if (!console_init()) {
        board_fail_stop(5U);
    }
    if (printf("[boot] SY-RTOS MP3 player uart=%lu 8N1 no-FPU\r\n", 115200UL) < 0) {
        board_fail_stop(6U);
    }
    os_init();
    if (!player_init(PLAYER_DEFAULT_FILE)) {
        board_fail_stop(2U);
    }
    if (!os_create_task(player_audio_task, "audio", NULL, 0U) ||
        !os_create_task(player_reader_task, "reader", NULL, 1U) ||
        !os_create_task(status_report_task, "status", NULL, 2U)) {
        board_fail_stop(3U);
    }
    os_start();
    board_fail_stop(4U);
}
