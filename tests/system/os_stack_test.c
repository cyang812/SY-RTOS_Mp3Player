#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "stm32f7xx.h"
#include "os.h"

TestCoreControl test_core;
TestSysTick test_systick;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;
uint32_t SystemCoreClock = 216000000U;

uint32_t *os_select_next(void);

void SystemCoreClockUpdate(void)
{
    SystemCoreClock = 216000000U;
}

static void dummy_task(void *argument)
{
    (void)argument;
}

int main(void)
{
    static const char *const expected_names[5] = {
        "audio", "reader", "status", "ui", "idle"
    };
    OsStackUsage usage = {0};
    uint32_t *saved_sp;
    uint32_t *audio_stack_base;
    uint32_t index;

    /* Before os_init(): count is 0 and all stack queries fail cleanly. */
    assert(os_stack_count() == 0U);
    assert(!os_stack_usage(0U, &usage));
    assert(!os_stack_usage(0U, NULL));

    /* After os_init() with zero application tasks: only idle is present at index 0. */
    os_init();
    test_primask = 0U;
    assert(os_stack_count() == 1U);
    assert(os_stack_usage(0U, &usage));
    assert(usage.name != NULL && strcmp(usage.name, "idle") == 0);
    assert(usage.stack_bytes == 16384U);
    assert(usage.used_bytes == 64U);
    assert(usage.free_bytes == 16320U);
    assert(!os_stack_usage(1U, &usage));
    assert(test_primask == 0U);

    /* Create the 4 application tasks (audio, reader, status, ui). */
    assert(os_create_task(dummy_task, "audio", NULL, 0U));
    assert(os_create_task(dummy_task, "reader", NULL, 1U));
    assert(os_create_task(dummy_task, "status", NULL, 2U));
    assert(os_create_task(dummy_task, "ui", NULL, 3U));

    test_primask = 1U;
    assert(os_stack_count() == 5U);
    assert(test_primask == 1U);
    test_primask = 0U;

    for (index = 0U; index < 5U; ++index) {
        memset(&usage, 0, sizeof usage);
        assert(os_stack_usage(index, &usage));
        assert(usage.name != NULL && strcmp(usage.name, expected_names[index]) == 0);
        assert(usage.stack_bytes == 16384U);
        assert(usage.used_bytes == 64U);
        assert(usage.free_bytes == 16320U);
    }
    assert(!os_stack_usage(5U, &usage));
    assert(!os_stack_usage(UINT32_MAX, &usage));
    assert(!os_stack_usage(0U, NULL));

    /* Select highest-priority task (audio) to obtain its initial saved_sp (&stack_base[4080]). */
    saved_sp = os_select_next();
    assert(saved_sp != NULL);
    assert(saved_sp[-1] == 0xA5A5A5A5UL);
    audio_stack_base = saved_sp - (OS_TASK_STACK_WORDS - 16U);
    assert(audio_stack_base[0] == 0xA5A5A5A5UL);

    /* Simulate deeper stack usage leaving 3072 untouched words (12288 free, 4096 used). */
    audio_stack_base[3072] = 0x12345678UL;
    assert(os_stack_usage(0U, &usage));
    assert(usage.stack_bytes == 16384U);
    assert(usage.used_bytes == 4096U);
    assert(usage.free_bytes == 12288U);

    /* Overwrite all remaining low words down to stack_base[0]: 0 free bytes, no out-of-bounds read. */
    for (index = 0U; index <= 3072U; ++index) {
        audio_stack_base[index] = 0xDEADBEEFUL;
    }
    assert(os_stack_usage(0U, &usage));
    assert(usage.stack_bytes == 16384U);
    assert(usage.used_bytes == 16384U);
    assert(usage.free_bytes == 0U);

    /* Adjacent reader and idle stacks remain untouched at their 64-byte initial frames. */
    assert(os_stack_usage(1U, &usage) && usage.used_bytes == 64U && usage.free_bytes == 16320U);
    assert(os_stack_usage(4U, &usage) && usage.used_bytes == 64U && usage.free_bytes == 16320U);

    puts("PASS: SY-RTOS stack watermark painting and inspection");
    return 0;
}
