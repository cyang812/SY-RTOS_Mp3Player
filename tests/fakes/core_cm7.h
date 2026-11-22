#ifndef TEST_CORE_CM7_H
#define TEST_CORE_CM7_H

#include <stdint.h>

#define __I volatile const
#define __O volatile
#define __IO volatile
#define __STATIC_INLINE static inline
#define __STATIC_FORCEINLINE static inline
#define __weak
#define __packed
#define __RAM_FUNC
#define __FPU_USED 0U
#ifdef TEST_CORE_CONTEXT
extern uint32_t test_primask;
extern uint32_t test_ipsr;
extern uint32_t test_basepri;
extern uint32_t test_faultmask;
#define __get_PRIMASK() test_primask
#define __get_IPSR() test_ipsr
#define __get_BASEPRI() test_basepri
#define __get_FAULTMASK() test_faultmask
#define __disable_irq() (test_primask = 1U)
#define __set_PRIMASK(value) (test_primask = (value))
#else
#define __get_PRIMASK() 0U
#define __get_IPSR() 0U
#define __get_BASEPRI() 0U
#define __get_FAULTMASK() 0U
#define __disable_irq() ((void)0)
#define __set_PRIMASK(value) ((void)(value))
#endif
#define __DMB() ((void)0)
#define SCB_CCR_DC_Msk (1UL << 16)

/* Only the CPU boundary is replaced; HAL/device structures remain SDK-owned. */
typedef struct {
    uint32_t CCR;
} TestCoreControl;
extern TestCoreControl test_core;
#define SCB (&test_core)

#ifdef TEST_DISPLAY
#define __DSB() ((void)0)
#define __ISB() ((void)0)
#endif

#ifdef TEST_AUDIO_OUTPUT
typedef struct {
    uint32_t CYCCNT;
} TestCoreTrace;
extern TestCoreTrace test_dwt;
#define DWT (&test_dwt)
#define __DSB() ((void)0)
#endif

#endif
