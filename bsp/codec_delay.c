#include "wm8994.h"
#include "stm32f7xx_hal.h"
#include "board.h"
#include "os.h"

void AUDIO_IO_Delay(uint32_t delay)
{
    if (delay >= INT32_MAX || __get_IPSR() != 0 || __get_PRIMASK() != 0 ||
        __get_BASEPRI() != 0 || __get_FAULTMASK() != 0) {
        board_fail_stop(8U);
    }
    /* Codec callbacks are task-only; round up to preserve the minimum wait. */
    os_delay_ms(delay + 1U);
}
