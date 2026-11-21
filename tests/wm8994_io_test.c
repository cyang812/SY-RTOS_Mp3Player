#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "wm8994.h"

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

void AUDIO_IO_Delay(uint32_t delay)
{
    (void)delay;
}

int main(void)
{
    assert(wm8994_ReadID(0x34) == WM8994_ID);
    puts("PASS: WM8994 register I/O preserves the full 16-bit chip ID");
    return 0;
}
