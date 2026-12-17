/* Derived from ST X-CUBE-SBSFU 2.9.0, adapted for STM32F746NGH6 1 MiB Single-Bank Flash.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#include "main.h"
#include "sfu_low_level_flash_int.h"
#include "sfu_low_level_security.h"
#include "se_interface_bootloader.h"
#include "sfu_fsm_states.h"
#include "sfu_error.h"
#include "sbsfu_layout.h"
#include <string.h>

#define NB_PAGE_SECTOR_PER_ERASE 1U
#define F746_FLASH_END           UINT32_C(0x08100000)

/* STM32F746NGH6 Single-Bank 1 MiB Flash sector table (Sectors 0..7) */
uint32_t FlashSectorsAddress[] = {
  0x08000000U, 0x08008000U, 0x08010000U, 0x08018000U,
  0x08020000U, 0x08040000U, 0x08080000U, 0x080C0000U,
  0x08100000U
};

static SFU_ErrorStatus SFU_LL_FLASH_INT_Clear_Error(void);

static uint32_t SFU_LL_RangeInside(uint32_t addr, uint32_t len, uint32_t base, uint32_t end_excl)
{
  return ((len != 0U) && (addr >= base) && (addr < end_excl) && (len <= (end_excl - addr))) ? 1U : 0U;
}

static void SFU_LL_InvalidateFlashCache(uint32_t addr, uint32_t len)
{
  if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U)
  {
    uint32_t aligned_addr = addr & ~31U;
    uint32_t aligned_len = ((addr + len - aligned_addr) + 31U) & ~31U;
    SCB_InvalidateDCache_by_Addr((uint32_t *)aligned_addr, (int32_t)aligned_len);
  }
}

SFU_ErrorStatus SFU_LL_FLASH_INT_Init(void)
{
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_INT_Erase_Size(SFU_FLASH_StatusTypeDef *pFlashStatus, uint8_t *pStart, uint32_t Length)
{
  uint32_t sector_error = 0U;
  uint32_t start = (uint32_t)pStart;
  FLASH_EraseInitTypeDef p_erase_init;
  SFU_ErrorStatus e_ret_status = SFU_ERROR;
  uint32_t first_sector;
  uint32_t nb_sectors;
  uint32_t chunk_nb_sectors;

  if (pFlashStatus == NULL)
  {
    return SFU_ERROR;
  }
  *pFlashStatus = SFU_FLASH_ERR_ERASE;

  /* Protect boot/SE sectors (0x08000000..0x0803FFFF) from every erase operation */
  if (SFU_LL_RangeInside(start, Length, SBSFU_ACTIVE_BASE, F746_FLASH_END) == 0U)
  {
    return SFU_ERROR;
  }

  first_sector = SFU_LL_FLASH_INT_GetSector(start);
  if (first_sector < 5U)
  {
    return SFU_ERROR;
  }

  *pFlashStatus = SFU_FLASH_SUCCESS;
  e_ret_status = SFU_LL_FLASH_INT_Clear_Error();
  if (e_ret_status == SFU_SUCCESS)
  {
    if (HAL_FLASH_Unlock() == HAL_OK)
    {
      nb_sectors = SFU_LL_FLASH_INT_GetSector(start + Length - 1U) - first_sector + 1U;
      p_erase_init.TypeErase    = FLASH_TYPEERASE_SECTORS;
      p_erase_init.VoltageRange = FLASH_VOLTAGE_RANGE_3;
      do
      {
        chunk_nb_sectors = (nb_sectors >= NB_PAGE_SECTOR_PER_ERASE) ? NB_PAGE_SECTOR_PER_ERASE : nb_sectors;
        p_erase_init.Sector    = first_sector;
        p_erase_init.NbSectors = chunk_nb_sectors;
        first_sector += chunk_nb_sectors;
        nb_sectors   -= chunk_nb_sectors;
        if (HAL_FLASHEx_Erase(&p_erase_init, &sector_error) != HAL_OK)
        {
          e_ret_status = SFU_ERROR;
          *pFlashStatus = SFU_FLASH_ERR_ERASE;
          break;
        }
        (void)SFU_LL_SECU_IWDG_Refresh();
      } while (nb_sectors > 0U);

      if (HAL_FLASH_Lock() != HAL_OK)
      {
        e_ret_status = SFU_ERROR;
        *pFlashStatus = SFU_FLASH_ERR_HAL;
      }
      SFU_LL_InvalidateFlashCache(start, Length);
    }
    else
    {
      e_ret_status = SFU_ERROR;
      *pFlashStatus = SFU_FLASH_ERR_HAL;
    }
  }
  return e_ret_status;
}

SFU_ErrorStatus SFU_LL_FLASH_INT_Write(SFU_FLASH_StatusTypeDef *pFlashStatus, uint8_t *pDestination,
                                       const uint8_t *pSource, uint32_t Length)
{
  SFU_ErrorStatus e_ret_status = SFU_ERROR;
  uint32_t i;
  uint32_t inside_header = 0U;
  uint32_t destination = (uint32_t)pDestination;

  if ((pFlashStatus == NULL) || (pSource == NULL))
  {
    return SFU_ERROR;
  }
  *pFlashStatus = SFU_FLASH_ERROR;

  /* Protect boot/SE sectors (0x08000000..0x0803FFFF) and require word alignment */
  if (((destination & 3U) != 0U) || ((Length & 3U) != 0U) ||
      (SFU_LL_RangeInside(destination, Length, SBSFU_ACTIVE_BASE, F746_FLASH_END) == 0U))
  {
    return SFU_ERROR;
  }

  for (i = 0U; i < SFU_NB_MAX_ACTIVE_IMAGE; i++)
  {
    if ((destination >= SlotHeaderAdd[SLOT_ACTIVE_1 + i]) &&
        ((destination + Length) <= (SlotHeaderAdd[SLOT_ACTIVE_1 + i] + SFU_IMG_IMAGE_OFFSET)))
    {
      inside_header = 1U;
    }
  }

  if (inside_header == 1U)
  {
    SE_StatusTypeDef se_status;
    if (SE_SFU_IMG_Write(&se_status, (uint8_t *)destination, pSource, Length) == SE_SUCCESS)
    {
      SFU_LL_InvalidateFlashCache(destination, Length);
      e_ret_status = SFU_SUCCESS;
      *pFlashStatus = SFU_FLASH_SUCCESS;
    }
    return e_ret_status;
  }

  e_ret_status = SFU_LL_FLASH_INT_Clear_Error();
  if (e_ret_status == SFU_SUCCESS)
  {
    if (HAL_FLASH_Unlock() != HAL_OK)
    {
      *pFlashStatus = SFU_FLASH_ERR_HAL;
      return SFU_ERROR;
    }
    for (i = 0U; (i < Length) && (e_ret_status == SFU_SUCCESS); i += sizeof(SFU_LL_FLASH_write_t))
    {
      uint32_t word;
      (void)memcpy(&word, pSource + i, sizeof(word));
      *pFlashStatus = SFU_FLASH_ERROR;
      if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, destination + i, word) == HAL_OK)
      {
        SFU_LL_InvalidateFlashCache(destination + i, sizeof(word));
        if (*(volatile uint32_t *)(destination + i) != word)
        {
          *pFlashStatus = SFU_FLASH_ERR_WRITINGCTRL;
          e_ret_status = SFU_ERROR;
        }
        else
        {
          *pFlashStatus = SFU_FLASH_SUCCESS;
        }
      }
      else
      {
        *pFlashStatus = SFU_FLASH_ERR_WRITING;
        e_ret_status = SFU_ERROR;
      }
    }
    if (HAL_FLASH_Lock() != HAL_OK)
    {
      e_ret_status = SFU_ERROR;
      *pFlashStatus = SFU_FLASH_ERR_HAL;
    }
  }
  return e_ret_status;
}

SFU_ErrorStatus SFU_LL_FLASH_INT_Read(uint8_t *pDestination, const uint8_t *pSource, uint32_t Length)
{
  uint32_t i;
  uint32_t inside_header = 0U;
  uint32_t source = (uint32_t)pSource;

  if ((pDestination == NULL) ||
      (SFU_LL_RangeInside(source, Length, SBSFU_ACTIVE_BASE, F746_FLASH_END) == 0U))
  {
    return SFU_ERROR;
  }

  for (i = 0U; i < SFU_NB_MAX_ACTIVE_IMAGE; i++)
  {
    if ((source >= SlotHeaderAdd[SLOT_ACTIVE_1 + i]) &&
        ((source + Length) <= (SlotHeaderAdd[SLOT_ACTIVE_1 + i] + SFU_IMG_IMAGE_OFFSET)))
    {
      inside_header = 1U;
    }
  }

  if (inside_header == 1U)
  {
    SE_StatusTypeDef se_status;
    return (SE_SFU_IMG_Read(&se_status, pDestination, pSource, Length) == SE_SUCCESS) ? SFU_SUCCESS : SFU_ERROR;
  }

  (void)memcpy(pDestination, pSource, Length);
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_INT_Compare(const uint8_t *pFlash, const uint32_t Pattern1,
                                         const uint32_t Pattern2, uint32_t Length)
{
  uint32_t flash = (uint32_t)pFlash;
  uint32_t i;

  if (((flash & 3U) != 0U) || ((Length & 3U) != 0U) ||
      (SFU_LL_RangeInside(flash, Length, SBSFU_ACTIVE_BASE, F746_FLASH_END) == 0U))
  {
    return SFU_ERROR;
  }

  for (i = 0U; i < Length; i += 4U)
  {
    uint32_t v = *(const volatile uint32_t *)(flash + i);
    if ((v != Pattern1) && (v != Pattern2))
    {
      return SFU_ERROR;
    }
  }
  return (i == Length) ? SFU_SUCCESS : SFU_ERROR;
}

uint32_t SFU_LL_FLASH_INT_GetSector(uint32_t Add)
{
  uint32_t sector = 0U;
  while ((sector < 8U) && (Add >= FlashSectorsAddress[sector + 1U]))
  {
    sector++;
  }
  return sector;
}

static SFU_ErrorStatus SFU_LL_FLASH_INT_Clear_Error(void)
{
  if (HAL_FLASH_Unlock() == HAL_OK)
  {
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    if (HAL_FLASH_Lock() == HAL_OK)
    {
      return SFU_SUCCESS;
    }
  }
  return SFU_ERROR;
}

#if defined(__ICCARM__)
#pragma optimize=none
#endif
void NMI_Handler(void)
{
  for (;;) {}
}

void HardFault_Handler(void)
{
  SFU_EXCPT_IrqExceptionHandler(SFU_EXCPT_HARD_FAULT);
}
