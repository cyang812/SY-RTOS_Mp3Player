/* External QSPI flash adapter for STM32F746G-Discovery SBSFU download staging.
 * Delegates strictly to standalone boot/sbsfu_qspi.c; fonts (0x00000000..0x007FFFFF),
 * metadata (0x009FD000..0x009FFFFF), and settings (0x00FFE000..0x00FFFFFF) are unreachable. */

#include "main.h"
#include "sfu_low_level_flash_ext.h"
#include "sbsfu_qspi.h"

static bool to_qspi_offset(uint32_t cpu_addr, uint32_t *offset)
{
  if (cpu_addr < EXTERNAL_FLASH_ADDRESS)
  {
    return false;
  }
  *offset = cpu_addr - EXTERNAL_FLASH_ADDRESS;
  return true;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Init(void)
{
  return sbsfu_qspi_init() ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Erase_Size(SFU_FLASH_StatusTypeDef *pFlashStatus, uint8_t *pStart, uint32_t Length)
{
  uint32_t offset;
  if (pFlashStatus == NULL)
  {
    return SFU_ERROR;
  }
  *pFlashStatus = SFU_FLASH_ERR_ERASE;
  if (!to_qspi_offset((uint32_t)pStart, &offset) || !sbsfu_qspi_download_erase(offset, Length))
  {
    return SFU_ERROR;
  }
  *pFlashStatus = SFU_FLASH_SUCCESS;
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Write(SFU_FLASH_StatusTypeDef *pFlashStatus, uint8_t *pDestination,
                                       const uint8_t *pSource, uint32_t Length)
{
  uint32_t offset;
  if (pFlashStatus == NULL)
  {
    return SFU_ERROR;
  }
  if (Length == 0U)
  {
    *pFlashStatus = SFU_FLASH_SUCCESS;
    return SFU_SUCCESS;
  }
  *pFlashStatus = SFU_FLASH_ERR_WRITING;
  if ((pSource == NULL) || !to_qspi_offset((uint32_t)pDestination, &offset) ||
      !sbsfu_qspi_download_write(offset, pSource, Length))
  {
    return SFU_ERROR;
  }
  *pFlashStatus = SFU_FLASH_SUCCESS;
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Read(uint8_t *pDestination, const uint8_t *pSource, uint32_t Length)
{
  uint32_t offset;
  if ((pDestination == NULL) || !to_qspi_offset((uint32_t)pSource, &offset) ||
      !sbsfu_qspi_download_read(offset, pDestination, Length))
  {
    return SFU_ERROR;
  }
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Compare(const uint8_t *pFlash, const uint32_t Pattern1,
                                         const uint32_t Pattern2, uint32_t Length)
{
  uint32_t offset;
  if (!to_qspi_offset((uint32_t)pFlash, &offset) ||
      !sbsfu_qspi_download_compare(offset, Pattern1, Pattern2, Length))
  {
    return SFU_ERROR;
  }
  return SFU_SUCCESS;
}

SFU_ErrorStatus SFU_LL_FLASH_EXT_Config_Exe(uint32_t SlotNumber)
{
  UNUSED(SlotNumber);
  /* Active slot executes from internal flash; no QSPI XIP in bootloader */
  return SFU_SUCCESS;
}
