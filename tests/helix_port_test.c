#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include "assembly.h"

int main(void)
{
    assert(MULSHIFT32(0x40000000, 0x40000000) == 0x10000000);
    assert(MULSHIFT32(INT32_MIN, 1) == -1);
    assert(MULSHIFT32(INT32_MIN, INT32_MIN) == 0x40000000);
    assert(CLZ(0) == 32);
    assert(CLZ(1) == 31);
    assert(CLZ(INT32_MIN) == 0);
    assert(FASTABS(-12345) == 12345);
    assert(MADD64(-4, INT32_MIN, 1) == INT64_C(-2147483652));
    assert((uint64_t)MADD64(INT64_MAX, 1, 1) == UINT64_C(0x8000000000000000));
    assert(SAR64(-1, 63) == -1);
    assert(SAR64(-1, 64) == -1);
    assert(SHL64(1, 32) == INT64_C(4294967296));
    assert((uint64_t)SHL64(1, 63) == UINT64_C(0x8000000000000000));
    assert(SHL64(1, 64) == 0);
    puts("PASS: fixed-point arithmetic known answers");
    return 0;
}
