#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "stm32f7xx_hal.h"
#include "sfu_low_level_flash_int.h"
#include "sfu_low_level_security.h"
#include "se_interface_bootloader.h"
#include "sfu_error.h"
#include "sbsfu_layout.h"

TestCoreControl test_core;
TestMpuControl test_mpu;
TestSysTickControl test_systick;
TestNvicControl test_nvic;
USART_TypeDef test_usart;
GPIO_TypeDef test_uart_gpio[2];
GPIO_TypeDef test_gpio[2];
GPIO_TypeDef test_board_gpio;
FLASH_TypeDef test_flash_regs;
uint32_t test_primask;
uint32_t test_ipsr;
uint32_t test_basepri;
uint32_t test_faultmask;

const uint32_t SlotHeaderAdd[NB_SLOTS] = {
    0U,
    SBSFU_ACTIVE_BASE,
    0U,
    0U,
    0U
};

static unsigned scb_dcache_inv_calls;
static unsigned flash_erase_calls;
static unsigned flash_erase_last_sector;
static unsigned flash_erase_last_count;
static unsigned se_header_writes;
static unsigned se_header_reads;

void test_handoff_set_latency(uint32_t lat) { (void)lat; }
void SCB_CleanInvalidateDCache(void) {}
void SCB_DisableDCache(void) {}
void SCB_InvalidateICache(void) {}
void SCB_DisableICache(void) {}
void SCB_InvalidateDCache_by_Addr(uint32_t *addr, int32_t dsize)
{
    (void)addr;
    (void)dsize;
    /* Calling SCB D-Cache maintenance from unprivileged flash drivers triggers BFAR=0xE000ED14! */
    ++scb_dcache_inv_calls;
}

HAL_StatusTypeDef HAL_FLASH_Unlock(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_FLASH_Lock(void) { return HAL_OK; }
HAL_StatusTypeDef HAL_FLASHEx_Erase(FLASH_EraseInitTypeDef *pEraseInit, uint32_t *SectorError)
{
    ++flash_erase_calls;
    flash_erase_last_sector = pEraseInit->Sector;
    flash_erase_last_count = pEraseInit->NbSectors;
    *SectorError = 0xFFFFFFFFUL;
    return HAL_OK;
}
HAL_StatusTypeDef HAL_FLASH_Program(uint32_t TypeProgram, uint32_t Address, uint64_t Data)
{
    (void)TypeProgram;
    (void)Address;
    (void)Data;
    return HAL_OK;
}

SFU_ErrorStatus SFU_LL_SECU_IWDG_Refresh(void) { return SFU_SUCCESS; }
void SFU_EXCPT_IrqExceptionHandler(SFU_EXCPT_IdTypeDef eExceptionId) { (void)eExceptionId; }

SE_ErrorStatus SE_SFU_IMG_Write(SE_StatusTypeDef *peSE_Status, uint8_t *pDestination,
                                const uint8_t *pSource, uint32_t Length)
{
    (void)pDestination;
    (void)pSource;
    (void)Length;
    *peSE_Status = SE_OK;
    ++se_header_writes;
    return SE_SUCCESS;
}

SE_ErrorStatus SE_SFU_IMG_Read(SE_StatusTypeDef *peSE_Status, uint8_t *pDestination,
                               const uint8_t *pSource, uint32_t Length)
{
    (void)pSource;
    memset(pDestination, 0x5A, Length);
    *peSE_Status = SE_OK;
    ++se_header_reads;
    return SE_SUCCESS;
}

int main(void)
{
    SFU_FLASH_StatusTypeDef fstatus;
    uint8_t buf[512];

    memset(&test_core, 0, sizeof test_core);
    memset(&test_flash_regs, 0, sizeof test_flash_regs);
    memset(buf, 0xA5, sizeof buf);
    /* D-Cache is enabled globally during SBSFU boot */
    test_core.CCR = SCB_CCR_DC_Msk | SCB_CCR_IC_Msk;

    /* Active-slot flash data & header MPU regions MUST be Normal Non-Cacheable so unprivileged
       erase/program never needs privileged SCB D-Cache maintenance and never reads stale words. */
    assert(SFU_PROTECT_MPU_FLASHACC_TEXV == MPU_TEX_LEVEL1);
    assert(SFU_PROTECT_MPU_FLASHACC_C == MPU_ACCESS_NOT_CACHEABLE);
    assert(SFU_PROTECT_MPU_FLASHACC_B == MPU_ACCESS_NOT_BUFFERABLE);
    assert(SFU_PROTECT_MPU_HEADER_TEXV == MPU_TEX_LEVEL1);
    assert(SFU_PROTECT_MPU_HEADER_C == MPU_ACCESS_NOT_CACHEABLE);
    assert(SFU_PROTECT_MPU_HEADER_B == MPU_ACCESS_NOT_BUFFERABLE);
    /* Boot/SE executable regions stay cacheable */
    assert(SFU_PROTECT_MPU_FLASHEXE_C == MPU_ACCESS_CACHEABLE);
    assert(SFU_PROTECT_MPU_EXEC_SE_C == MPU_ACCESS_CACHEABLE);

    /* Boot/SE sectors 0..4 (0x08000000..0x0803FFFF) MUST remain non-erasable & non-writable */
    assert(SFU_LL_FLASH_INT_Erase_Size(&fstatus, (uint8_t *)0x08000000U, 0x400U) == SFU_ERROR);
    assert(SFU_LL_FLASH_INT_Erase_Size(&fstatus, (uint8_t *)0x0803FC00U, 0x400U) == SFU_ERROR);
    assert(SFU_LL_FLASH_INT_Write(&fstatus, (uint8_t *)0x08010000U, buf, 4U) == SFU_ERROR);
    assert(flash_erase_calls == 0U);

    /* Active slot Sector 5..7 erase MUST succeed without touching privileged SCB registers */
    assert(SFU_LL_FLASH_INT_Erase_Size(&fstatus, (uint8_t *)0x08040000U, 0x400U) == SFU_SUCCESS);
    assert(fstatus == SFU_FLASH_SUCCESS);
    assert(flash_erase_calls == 1U);
    assert(flash_erase_last_sector == 5U && flash_erase_last_count == 1U);
    assert(scb_dcache_inv_calls == 0U);

    /* Active slot header write/read MUST route via SE without touching privileged SCB registers */
    assert(SFU_LL_FLASH_INT_Write(&fstatus, (uint8_t *)0x08040000U, buf, sizeof buf) == SFU_SUCCESS);
    assert(fstatus == SFU_FLASH_SUCCESS);
    assert(se_header_writes == 1U);
    assert(scb_dcache_inv_calls == 0U);

    assert(SFU_LL_FLASH_INT_Read(buf, (const uint8_t *)0x08040000U, sizeof buf) == SFU_SUCCESS);
    assert(se_header_reads == 1U);

    puts("PASS: unprivileged internal flash erase/write never touches SCB and active-slot MPU regions are Non-Cacheable");
    return 0;
}
