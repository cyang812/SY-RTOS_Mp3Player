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
#define SCB_CCR_IC_Msk (1UL << 17)

/* Only the CPU boundary is replaced; HAL/device structures remain SDK-owned. */
typedef struct {
    uint32_t CCR;
    uint32_t CPACR;
} TestCoreControl;
extern TestCoreControl test_core;
#define SCB (&test_core)

#ifdef TEST_BOARD
#define MPU_CTRL_ENABLE_Msk 1UL
#define MPU_CTRL_PRIVDEFENA_Msk (1UL << 2)
#define FPU_FPCCR_ASPEN_Msk (1UL << 31)
#define FPU_FPCCR_LSPEN_Msk (1UL << 30)
#define CoreDebug_DEMCR_TRCENA_Msk (1UL << 24)
#define DWT_CTRL_NOCYCCNT_Msk (1UL << 25)
#define DWT_CTRL_CYCCNTENA_Msk 1UL

typedef struct {
    uint32_t CTRL;
} TestMpuControl;

typedef struct {
    uint32_t FPCCR;
} TestFpuControl;

typedef struct {
    uint32_t DEMCR;
} TestCoreDebug;

typedef struct {
    uint32_t CTRL;
    uint32_t CYCCNT;
    uint32_t LAR;
} TestBoardTrace;

extern TestMpuControl test_mpu;
extern TestFpuControl test_fpu;
extern TestCoreDebug test_core_debug;
extern TestBoardTrace test_dwt;

#define MPU (&test_mpu)
#define FPU (&test_fpu)
#define CoreDebug (&test_core_debug)
#define DWT (&test_dwt)
#define __DSB() ((void)0)
#define __ISB() ((void)0)

void SCB_EnableDCache(void);
void SCB_DisableDCache(void);
void SCB_CleanInvalidateDCache(void);
void SCB_EnableICache(void);
void test_board_nop(void);
void test_board_wfi(void);
#define __NOP() test_board_nop()
#define __WFI() test_board_wfi()
#endif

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
