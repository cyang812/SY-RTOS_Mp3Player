#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "stm32f7xx_hal.h"
#include "sfu_low_level.h"

TestCoreControl test_core;
TestMpuControl test_mpu;
TestSysTickControl test_systick;
TestNvicControl test_nvic;
USART_TypeDef test_usart;
GPIO_TypeDef test_uart_gpio[2];
GPIO_TypeDef test_gpio[2];
GPIO_TypeDef test_board_gpio;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

static unsigned rcc_deinit_calls;
static unsigned qspi_deinit_calls;
static unsigned dcache_disables;
static unsigned icache_disables;
static uint32_t flash_latency;

void sbsfu_qspi_deinit(void) { ++qspi_deinit_calls; }
HAL_StatusTypeDef HAL_CRC_Init(CRC_HandleTypeDef *hcrc) { (void)hcrc; return HAL_OK; }
HAL_StatusTypeDef HAL_CRC_DeInit(CRC_HandleTypeDef *hcrc) { (void)hcrc; return HAL_OK; }
uint32_t HAL_CRC_Calculate(CRC_HandleTypeDef *hcrc, uint32_t pBuffer[], uint32_t BufferLength) {
    (void)hcrc; (void)pBuffer; (void)BufferLength; return 0U;
}
HAL_StatusTypeDef HAL_RCCEx_PeriphCLKConfig(RCC_PeriphCLKInitTypeDef *p) { (void)p; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Init(UART_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_DeInit(UART_HandleTypeDef *h) { (void)h; return HAL_OK; }
HAL_StatusTypeDef HAL_UART_Transmit(UART_HandleTypeDef *h, const uint8_t *d, uint16_t s, uint32_t t) {
    (void)h; (void)d; (void)s; (void)t; return HAL_OK;
}
HAL_StatusTypeDef HAL_UART_Receive(UART_HandleTypeDef *h, uint8_t *d, uint16_t s, uint32_t t) {
    (void)h; (void)d; (void)s; (void)t; return HAL_OK;
}
void HAL_GPIO_Init(GPIO_TypeDef *g, GPIO_InitTypeDef *i) { (void)g; (void)i; }
void HAL_GPIO_DeInit(GPIO_TypeDef *g, uint32_t p) { (void)g; (void)p; }
void HAL_MPU_Disable(void) { test_mpu.CTRL = 0U; }
void SCB_CleanInvalidateDCache(void) {}
void SCB_DisableDCache(void) { test_core.CCR &= ~SCB_CCR_DC_Msk; ++dcache_disables; }
void SCB_InvalidateICache(void) {}
void SCB_DisableICache(void) { test_core.CCR &= ~SCB_CCR_IC_Msk; ++icache_disables; }
void test_handoff_set_latency(uint32_t lat) { flash_latency = lat; }

/* Reproduce real ST STM32F7 HAL_RCC_DeInit() behavior: it calls HAL_InitTick() which re-enables SysTick! */
HAL_StatusTypeDef HAL_RCC_DeInit(void)
{
    ++rcc_deinit_calls;
    test_systick.LOAD = 15999U;
    test_systick.VAL = 1234U;
    test_systick.CTRL = 0x7U; /* CLKSOURCE | TICKINT | ENABLE */
    test_core.ICSR |= SCB_ICSR_PENDSTSET_Msk;
    return HAL_OK;
}

int main(void)
{
    uint32_t i;
    memset(&test_core, 0, sizeof test_core);
    memset(&test_mpu, 0, sizeof test_mpu);
    memset(&test_systick, 0, sizeof test_systick);
    memset(&test_nvic, 0, sizeof test_nvic);
    test_core.CCR = SCB_CCR_DC_Msk | SCB_CCR_IC_Msk;
    test_mpu.CTRL = MPU_CTRL_ENABLE_Msk;
    test_systick.CTRL = 0x7U;
    test_systick.LOAD = 215999U;
    flash_latency = 7U;

    SFU_LL_PrepareForAppLaunch(0x08040400U);

    assert(rcc_deinit_calls == 1U);
    assert(qspi_deinit_calls == 1U);
    assert(flash_latency == FLASH_LATENCY_0);
    /* SysTick MUST remain disabled & pending bits cleared AFTER HAL_RCC_DeInit()! */
    assert(test_systick.CTRL == 0U);
    assert(test_systick.LOAD == 0U);
    assert(test_systick.VAL == 0U);
    assert((test_core.ICSR & (SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk)) ==
           (SCB_ICSR_PENDSTCLR_Msk | SCB_ICSR_PENDSVCLR_Msk));
    for (i = 0U; i < 8U; ++i) {
        assert(test_nvic.ICER[i] == 0xFFFFFFFFUL);
        assert(test_nvic.ICPR[i] == 0xFFFFFFFFUL);
    }
    assert(dcache_disables == 1U && icache_disables == 1U);
    assert((test_core.CCR & (SCB_CCR_DC_Msk | SCB_CCR_IC_Msk)) == 0U);
    assert(test_mpu.CTRL == 0U);
    assert(test_core.VTOR == 0x08040400U);

    puts("PASS: SFU_LL_PrepareForAppLaunch leaves SysTick off after HAL_RCC_DeInit, disables caches/MPU and sets VTOR");
    return 0;
}
