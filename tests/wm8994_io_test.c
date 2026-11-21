#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "wm8994.h"
#include "os.h"
#include "board.h"
#include "stm32f7xx_hal.h"
#include <setjmp.h>
#include <stdbool.h>

static uint32_t sleeping_ms;
static uint32_t busy_ms;
static uint32_t sleep_calls;
static jmp_buf bad_delay;
static uint32_t fault_code;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

void os_delay_ms(uint32_t delay)
{
    sleeping_ms += delay;
    sleep_calls++;
}

void HAL_Delay(uint32_t delay)
{
    busy_ms += delay;
}

void board_fail_stop(uint32_t code)
{
    fault_code = code;
    longjmp(bad_delay, 1);
}

void AUDIO_IO_Init(void)
{
}

void AUDIO_IO_DeInit(void)
{
}

void AUDIO_IO_Write(uint16_t address, uint16_t reg, uint16_t value)
{
    (void)address;
    (void)reg;
    (void)value;
}

uint16_t AUDIO_IO_Read(uint16_t address, uint16_t reg)
{
    assert(address == 0x34 && reg == WM8994_CHIPID_ADDR);
    return 0x8994;
}

int main(void)
{
    uint32_t *const masks[] = {&test_primask, &test_ipsr, &test_basepri, &test_faultmask};
    size_t index;
    assert(wm8994_ReadID(0x34) == WM8994_ID);
    AUDIO_IO_Delay(50);
    AUDIO_IO_Delay(300);
    AUDIO_IO_Delay(15);
    AUDIO_IO_Delay(257);
    assert(busy_ms == 0 && sleep_calls == 4 && sleeping_ms == 626);
    if (setjmp(bad_delay) == 0) {
        AUDIO_IO_Delay(UINT32_MAX);
        assert(!"Unrepresentable codec delay returned");
    }
    assert(fault_code == 8U);
    for (index = 0; index < sizeof masks / sizeof masks[0]; ++index) {
        *masks[index] = 1;
        if (setjmp(bad_delay) == 0) {
            AUDIO_IO_Delay(50);
            assert(!"Masked/ISR codec delay returned");
        }
        assert(fault_code == 8U && *masks[index] == 1 && sleep_calls == 4);
        *masks[index] = 0;
    }
    puts("PASS: WM8994 register I/O preserves the full 16-bit chip ID");
    puts("PASS: codec startup delays yield with minimum-duration rounding");
    return 0;
}
