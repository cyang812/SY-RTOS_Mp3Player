/* Derived from ST X-CUBE-SBSFU 2.9.0 STM32F769I-Discovery SECoreBin, adapted for STM32F746NGH6.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#define SE_LOW_LEVEL_C

#include "se_low_level.h"
#include "se_exception.h"
#include "sbsfu_layout.h"
#include <string.h>

#define F746_FLASH_END  UINT32_C(0x08100000)
#define F746_RAM_END    UINT32_C(0x2004FFFF)

static CRC_HandleTypeDef CrcHandle;

/* STM32F746NGH6 Single-Bank 1 MiB Flash sector map (8 sectors: 4x32K, 1x128K, 3x256K) */
static const uint32_t FlashSectorsAddress[] = {
  0x08000000U, 0x08008000U, 0x08010000U, 0x08018000U,
  0x08020000U, 0x08040000U, 0x08080000U, 0x080C0000U,
  0x08100000U
};

static uint32_t SE_LL_GetSector(uint32_t Address)
{
  uint32_t sector = 0U;
  while ((sector < 8U) && (Address >= FlashSectorsAddress[sector + 1U]))
  {
    sector++;
  }
  return sector;
}

static uint32_t SE_LL_RangeInside(uint32_t addr, uint32_t len, uint32_t base, uint32_t end_excl)
{
  return ((len != 0U) && (addr >= base) && (addr < end_excl) && (len <= (end_excl - addr))) ? 1U : 0U;
}

SE_ErrorStatus SE_LL_CRC_Config(void)
{
  CrcHandle.Instance = CRC;
  CrcHandle.Init.InputDataInversionMode = CRC_INPUTDATA_INVERSION_NONE;
  CrcHandle.Init.OutputDataInversionMode = CRC_OUTPUTDATA_INVERSION_DISABLE;
  CrcHandle.Init.DefaultPolynomialUse = DEFAULT_POLYNOMIAL_ENABLE;
  CrcHandle.Init.DefaultInitValueUse = DEFAULT_INIT_VALUE_ENABLE;
  CrcHandle.InputDataFormat = CRC_INPUTDATA_FORMAT_WORDS;
  return (HAL_CRC_Init(&CrcHandle) == HAL_OK) ? SE_SUCCESS : SE_ERROR;
}

SE_ErrorStatus SE_LL_CRC_Init(void)
{
  __HAL_RCC_CRC_CLK_ENABLE();
  return SE_LL_CRC_Config();
}

SE_ErrorStatus SE_LL_CRC_DeInit(void)
{
  return (HAL_CRC_DeInit(&CrcHandle) == HAL_OK) ? SE_SUCCESS : SE_ERROR;
}

uint32_t SE_LL_CRC_Calculate(uint32_t pBuffer[], uint32_t uBufferLength)
{
  return HAL_CRC_Calculate(&CrcHandle, pBuffer, uBufferLength);
}

SE_ErrorStatus SE_LL_FLASH_Erase(uint8_t *pStart, uint32_t Length)
{
  uint32_t sector_error = 0U;
  uint32_t start = (uint32_t)pStart;
  FLASH_EraseInitTypeDef p_erase_init;
  SE_ErrorStatus e_ret_status = SE_SUCCESS;

  /* Strictly forbid erasing boot/SE sectors (0x08000000..0x0803FFFF) or out-of-flash */
  if (SE_LL_RangeInside(start, Length, SBSFU_ACTIVE_BASE, F746_FLASH_END) == 0U)
  {
    return SE_ERROR;
  }

  if (HAL_FLASH_Unlock() == HAL_OK)
  {
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    p_erase_init.TypeErase    = FLASH_TYPEERASE_SECTORS;
    p_erase_init.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    p_erase_init.Sector       = SE_LL_GetSector(start);
    p_erase_init.NbSectors    = SE_LL_GetSector(start + Length - 1U) - p_erase_init.Sector + 1U;
    if ((p_erase_init.Sector < 5U) || (HAL_FLASHEx_Erase(&p_erase_init, &sector_error) != HAL_OK))
    {
      e_ret_status = SE_ERROR;
    }
    (void)HAL_FLASH_Lock();
  }
  else
  {
    e_ret_status = SE_ERROR;
  }
  return e_ret_status;
}

SE_ErrorStatus SE_LL_FLASH_Write(uint8_t *pDestination, const uint8_t *pSource, uint32_t Length)
{
  SE_ErrorStatus ret = SE_SUCCESS;
  uint32_t i;
  uint32_t destination = (uint32_t)pDestination;

  /* Only allow word-aligned writes inside SLOT_ACTIVE_1 header (0x08040000..0x080403FF) */
  if ((pSource == NULL) || ((destination & 3U) != 0U) || ((Length & 3U) != 0U) ||
      (SE_LL_RangeInside(destination, Length, SlotHeaderAdd[SLOT_ACTIVE_1],
                         SlotHeaderAdd[SLOT_ACTIVE_1] + SFU_IMG_IMAGE_OFFSET) == 0U))
  {
    return SE_ERROR;
  }

  if (HAL_FLASH_Unlock() == HAL_OK)
  {
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    for (i = 0U; i < Length; i += 4U)
    {
      uint32_t word;
      (void)memcpy(&word, pSource + i, sizeof(word));
      if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, destination + i, word) != HAL_OK)
      {
        ret = SE_ERROR;
        break;
      }
      __DSB();
      __ISB();
      if (*(volatile uint32_t *)(destination + i) != word)
      {
        ret = SE_ERROR;
        break;
      }
    }
    (void)HAL_FLASH_Lock();
  }
  else
  {
    ret = SE_ERROR;
  }
  return ret;
}

SE_ErrorStatus SE_LL_FLASH_Read(uint8_t *pDestination, const uint8_t *pSource, uint32_t Length)
{
  uint32_t source = (uint32_t)pSource;

  /* Only allow reads inside SLOT_ACTIVE_1 header (MPU Region 4 privileged window) */
  if ((pDestination == NULL) ||
      (SE_LL_RangeInside(source, Length, SlotHeaderAdd[SLOT_ACTIVE_1],
                         SlotHeaderAdd[SLOT_ACTIVE_1] + SFU_IMG_IMAGE_OFFSET) == 0U))
  {
    return SE_ERROR;
  }

  (void)memcpy(pDestination, pSource, Length);
  return SE_SUCCESS;
}

SE_ErrorStatus SE_LL_FLASH_EXT_Decrypt_Init(SE_FwRawHeaderTypeDef *pxSE_Metadata)
{
  UNUSED(pxSE_Metadata);
  return SE_SUCCESS;
}

SE_ErrorStatus SE_LL_Buffer_in_ram(void *pBuff, uint32_t Length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + Length - 1U;

  if ((Length != 0U) && (!((0xFFFFFFFFUL - addr_start) < Length)) &&
      (addr_start >= RAMDTCM_BASE) && (addr_end <= F746_RAM_END))
  {
    return SE_SUCCESS;
  }
  NVIC_SystemReset();
}

SE_ErrorStatus SE_LL_Buffer_in_SBSFU_ram(const void *pBuff, uint32_t Length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + Length - 1U;

  if ((Length != 0U) && (!((0xFFFFFFFFUL - addr_start) < Length)) &&
      (addr_start >= SB_REGION_RAM_START) && (addr_end <= SB_REGION_RAM_END))
  {
    return SE_SUCCESS;
  }
  NVIC_SystemReset();
}

SE_ErrorStatus SE_LL_Buffer_part_of_SE_ram(const void *pBuff, uint32_t Length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + Length - 1U;

  if (((Length != 0U) && (!(((addr_start < SE_REGION_RAM_START) && (addr_end < SE_REGION_RAM_START)) ||
                            ((addr_start > SE_REGION_RAM_END) && (addr_end > SE_REGION_RAM_END))))) ||
      ((0xFFFFFFFFUL - addr_start) < Length))
  {
    NVIC_SystemReset();
  }
  return SE_ERROR;
}

SE_ErrorStatus SE_LL_Buffer_part_of_SE_rom(const void *pBuff, uint32_t Length)
{
  uint32_t addr_start = (uint32_t)pBuff;
  uint32_t addr_end = addr_start + Length - 1U;

  if (((Length != 0U) && (!(((addr_start < SE_CODE_REGION_ROM_START) && (addr_end < SE_CODE_REGION_ROM_START)) ||
                            ((addr_start > SE_CODE_REGION_ROM_END) && (addr_end > SE_CODE_REGION_ROM_END))))) ||
      ((0xFFFFFFFFUL - addr_start) < Length))
  {
    NVIC_SystemReset();
  }
  return SE_ERROR;
}

SE_ErrorStatus SE_LL_Save_Disable_Irq(uint32_t *pIrqState, uint32_t IrqStateNb)
{
  UNUSED(pIrqState);
  UNUSED(IrqStateNb);
  return SE_ERROR;
}

SE_ErrorStatus SE_LL_Restore_Enable_Irq(uint32_t *pIrqState, uint32_t IrqStateNb)
{
  UNUSED(pIrqState);
  UNUSED(IrqStateNb);
  return SE_ERROR;
}

#if defined(__ICCARM__)
#pragma optimize=none
#endif
void NMI_Handler(void)
{
  SE_NMI_ExceptionHandler();
}

void HardFault_Handler(void)
{
  SE_NMI_ExceptionHandler();
}

void SE_LL_CORE_Cleanup(void)
{
}

SE_ErrorStatus SE_LL_Lock_Keys(void)
{
  return SE_SUCCESS;
}
