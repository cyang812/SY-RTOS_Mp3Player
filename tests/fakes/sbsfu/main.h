#ifndef MAIN_H
#define MAIN_H

#include <stddef.h>
#include <stdint.h>
#include "sbsfu_profile.h"

#define __IO volatile
#define __attribute__(value)
#define UNUSED(value) ((void)(value))

void HAL_Delay(uint32_t ms);

#endif
