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
#define __set_BASEPRI(value) (test_basepri = (value))
#ifndef __ISB
#define __ISB() ((void)0)
#endif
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
    uint32_t ICSR;
    uint32_t VTOR;
    uint32_t CCR;
    uint32_t CPACR;
} TestCoreControl;
extern TestCoreControl test_core;
#define SCB (&test_core)

#ifdef TEST_SBSFU_HANDOFF
#define SCB_ICSR_PENDSTSET_Msk (1UL << 26)
#define SCB_ICSR_PENDSTCLR_Msk (1UL << 25)
#define SCB_ICSR_PENDSVCLR_Msk (1UL << 27)
#define MPU_CTRL_ENABLE_Msk 1UL

typedef struct {
    volatile uint32_t CTRL;
    volatile uint32_t RNR;
    volatile uint32_t RBAR;
    volatile uint32_t RASR;
} TestMpuControl;

typedef struct {
    volatile uint32_t CTRL;
    volatile uint32_t LOAD;
    volatile uint32_t VAL;
} TestSysTickControl;

typedef struct {
    volatile uint32_t ICER[8];
    volatile uint32_t ICPR[8];
} TestNvicControl;

extern TestMpuControl test_mpu;
extern TestSysTickControl test_systick;
extern TestNvicControl test_nvic;
#define MPU (&test_mpu)
#define SysTick (&test_systick)
#define NVIC (&test_nvic)
#define __DSB() ((void)0)
#define __ISB() ((void)0)
void SCB_CleanInvalidateDCache(void);
void SCB_DisableDCache(void);
void SCB_InvalidateICache(void);
void SCB_DisableICache(void);
void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize);
#endif

#ifdef TEST_OS_KERNEL
#define __ALIGNED(x) __declspec(align(x))
#define SCB_ICSR_PENDSVSET_Msk (1UL << 28)
#define SCB_ICSR_PENDSVCLR_Msk (1UL << 27)
#define SCB_ICSR_PENDSTCLR_Msk (1UL << 25)
#define SCB_CCR_STKALIGN_Msk (1UL << 9)
#define SysTick_CTRL_CLKSOURCE_Msk (1UL << 2)
#define SysTick_CTRL_TICKINT_Msk (1UL << 1)
#define SysTick_CTRL_ENABLE_Msk 1UL

typedef struct {
    volatile uint32_t CTRL;
    volatile uint32_t LOAD;
    volatile uint32_t VAL;
} TestSysTick;

extern TestSysTick test_systick;
#define SysTick (&test_systick)
#define __enable_irq() (test_primask = 0U)
#define __set_FAULTMASK(value) (test_faultmask = (value))
#define __DSB() ((void)0)
#define __WFI() ((void)0)
#define __ASM(statement) ((void)(statement))

static inline void NVIC_SetPriorityGrouping(uint32_t priority_group)
{
    (void)priority_group;
}

static inline void NVIC_SetPriority(IRQn_Type IRQn, uint32_t priority)
{
    (void)IRQn;
    (void)priority;
}
#endif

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
#ifndef __ISB
#define __ISB() ((void)0)
#endif
void SCB_CleanDCache_by_Addr(uint32_t *addr, int32_t dsize);
void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize);
void SCB_CleanInvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize);
#endif

#ifdef TEST_AUDIO_OUTPUT
typedef struct {
    uint32_t CYCCNT;
} TestCoreTrace;
extern TestCoreTrace test_dwt;
#define DWT (&test_dwt)
#define __DSB() ((void)0)
#endif

#ifdef TEST_USB_MSC_DEVICE
#ifndef __DSB
#define __DSB() ((void)0)
#endif
#ifndef __ISB
#define __ISB() ((void)0)
#endif
#endif

#ifdef TEST_ETH_NET
#ifndef __DSB
#define __DSB() ((void)0)
#endif
#ifndef __ISB
#define __ISB() ((void)0)
#endif
#ifndef TEST_DISPLAY
void SCB_CleanDCache_by_Addr(uint32_t *addr, int32_t dsize);
void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize);
void SCB_CleanInvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize);
#endif
#endif

#endif
