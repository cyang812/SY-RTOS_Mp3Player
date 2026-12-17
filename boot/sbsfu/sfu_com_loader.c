/* Derived from ST X-CUBE-SBSFU 2.9.0 sfu_com_loader.c, adapted for STM32F746G-Discovery.
 * Quiesces stray text during Ymodem frame exchange and adds pre-session 'i' (protection inspect)
 * and 'm' (controlled reset-recoverable MPU isolation test) commands.
 * Original ST copyright & SLA0048 notices apply; see boot/LICENSE_ST.txt. */

#include "main.h"
#include "sfu_low_level.h"
#include "sfu_low_level_security.h"
#include "sfu_com_loader.h"
#include "sfu_trace.h"

#if (SECBOOT_LOADER == SECBOOT_USE_LOCAL_LOADER)

#define SFU_COM_LOADER_SERIAL_TIME_OUT ((uint32_t)100U)

#define IS_CAP_LETTER(c)    (((c) >= (uint8_t)'A') && ((c) <= (uint8_t)'F'))
#define IS_LC_LETTER(c)     (((c) >= (uint8_t)'a') && ((c) <= (uint8_t)'f'))
#define IS_09(c)            (((c) >= (uint8_t)'0') && ((c) <= (uint8_t)'9'))
#define ISVALIDHEX(c)       (IS_CAP_LETTER(c) || IS_LC_LETTER(c) || IS_09(c))
#define ISVALIDDEC(c)       IS_09(c)
#define CONVERTDEC(c)       ((c) - (uint8_t)'0')
#define CONVERTHEX_ALPHA(c) (IS_CAP_LETTER(c) ? ((c) - (uint8_t)'A' + 10U) : ((c) - (uint8_t)'a' + 10U))
#define CONVERTHEX(c)       (IS_09(c) ? ((c) - (uint8_t)'0') : CONVERTHEX_ALPHA(c))

static HAL_StatusTypeDef ReceivePacket(uint8_t *pData, uint32_t *puLength, uint32_t uTimeout, uint32_t session_begin);
static uint32_t Str2Int(uint8_t *pInputStr, uint32_t *pIntNum);

SFU_ErrorStatus SFU_COM_YMODEM_Receive(SFU_COM_YMODEM_StatusTypeDef *peCOMStatus, uint32_t *puSize)
{
  uint32_t i;
  uint32_t packet_length = 0U;
  uint32_t session_done = 0U;
  uint32_t file_done;
  uint32_t errors = 0U;
  uint32_t session_begin = 0U;
  uint32_t filesize = 0U;
  uint32_t packets_received;
  uint8_t *file_ptr;
  uint8_t file_size[SFU_COM_YMODEM_FILE_SIZE_LENGTH + 1U];
  uint8_t tmp;
  static uint8_t m_aPacketData[SFU_COM_YMODEM_PACKET_1K_SIZE + SFU_COM_YMODEM_PACKET_DATA_INDEX +
                               SFU_COM_YMODEM_PACKET_TRAILER_SIZE] __attribute__((aligned(8)));

  if ((peCOMStatus == NULL) || (puSize == NULL))
  {
    return SFU_ERROR;
  }

  *peCOMStatus = SFU_COM_YMODEM_OK;
  *puSize = 0U;

  while ((session_done == 0U) && (*peCOMStatus == SFU_COM_YMODEM_OK))
  {
    packets_received = 0U;
    file_done = 0U;
    while ((file_done == 0U) && (*peCOMStatus == SFU_COM_YMODEM_OK))
    {
      switch (ReceivePacket(m_aPacketData, &packet_length, SFU_COM_YMODEM_DOWNLOAD_TIMEOUT, session_begin))
      {
        case HAL_OK:
          errors = 0U;
          switch (packet_length)
          {
            case 3U:
              break;
            case 2U:
              (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_ACK);
              *peCOMStatus = SFU_COM_YMODEM_ABORT;
              break;
            case 0U:
              (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_ACK);
              *puSize = filesize;
              file_done = 1U;
              break;
            default:
              if (m_aPacketData[SFU_COM_YMODEM_PACKET_NUMBER_INDEX] != (packets_received & 0x000000FFU))
              {
                /* Wait for sender retransmission */
              }
              else
              {
                if (packets_received == 0U)
                {
                  if (m_aPacketData[SFU_COM_YMODEM_PACKET_DATA_INDEX] != 0U)
                  {
                    i = 0U;
                    file_ptr = m_aPacketData + SFU_COM_YMODEM_PACKET_DATA_INDEX;
                    while ((*file_ptr != 0U) && (i < SFU_COM_YMODEM_FILE_NAME_LENGTH))
                    {
                      i++;
                      file_ptr++;
                    }
                    file_ptr++;

                    i = 0U;
                    while ((*file_ptr != (uint8_t)' ') && (*file_ptr != 0U) && (i < SFU_COM_YMODEM_FILE_SIZE_LENGTH))
                    {
                      file_size[i] = *file_ptr;
                      i++;
                      file_ptr++;
                    }
                    file_size[i] = (uint8_t)'\0';

                    if ((Str2Int(file_size, &filesize) == 1U) &&
                        (SFU_COM_YMODEM_HeaderPktRxCpltCallback(filesize) == SFU_SUCCESS))
                    {
                      (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_ACK);
                      (void)SFU_LL_UART_Flush();
                      (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CRC16);
                    }
                    else
                    {
                      tmp = SFU_COM_YMODEM_CA;
                      (void)SFU_LL_UART_Transmit(&tmp, 1U, SFU_COM_YMODEM_NAK_TIMEOUT);
                      (void)SFU_LL_UART_Transmit(&tmp, 1U, SFU_COM_YMODEM_NAK_TIMEOUT);
                      *peCOMStatus = SFU_COM_YMODEM_DATA;
                      return SFU_ERROR;
                    }
                  }
                  else
                  {
                    (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_ACK);
                    file_done = 1U;
                    session_done = 1U;
                    break;
                  }
                }
                else
                {
                  if (SFU_COM_YMODEM_DataPktRxCpltCallback(&m_aPacketData[SFU_COM_YMODEM_PACKET_DATA_INDEX],
                                                           packet_length) == SFU_SUCCESS)
                  {
                    (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_ACK);
                  }
                  else
                  {
                    (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
                    (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
                    *peCOMStatus = SFU_COM_YMODEM_DATA;
                  }
                }
                packets_received++;
                session_begin = 1U;
              }
              break;
          }
          break;

        case HAL_BUSY:
          (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
          (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
          *peCOMStatus = SFU_COM_YMODEM_ABORT;
          break;

        default:
          if (session_begin > 0U)
          {
            errors++;
          }
          if (errors > SFU_COM_YMODEM_MAX_ERRORS)
          {
            (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
            (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CA);
            *peCOMStatus = SFU_COM_YMODEM_ABORT;
          }
          else
          {
            /* Pure Ymodem 'C' request: quiesce text output during Ymodem polling/exchange */
            (void)SFU_COM_Serial_PutByte(SFU_COM_YMODEM_CRC16);
            BSP_LED_Toggle(SFU_STATUS_LED);
          }
          break;
      }
    }
  }

  BSP_LED_Off(SFU_STATUS_LED);
  return (*peCOMStatus == SFU_COM_YMODEM_OK) ? SFU_SUCCESS : SFU_ERROR;
}

SFU_ErrorStatus SFU_COM_Serial_PutByte(uint8_t uParam)
{
  return SFU_LL_UART_Transmit(&uParam, 1U, SFU_COM_LOADER_SERIAL_TIME_OUT);
}

static uint32_t Str2Int(uint8_t *pInputStr, uint32_t *pIntNum)
{
  uint32_t i = 0U;
  uint32_t res = 0U;
  uint32_t val = 0U;
  uint8_t  digit;

  if (pInputStr[0] == (uint8_t)'\0')
  {
    return 0U;
  }

  if ((pInputStr[0] == (uint8_t)'0') && ((pInputStr[1] == (uint8_t)'x') || (pInputStr[1] == (uint8_t)'X')))
  {
    i = 2U;
    while ((i < 11U) && (pInputStr[i] != (uint8_t)'\0'))
    {
      if (ISVALIDHEX(pInputStr[i]))
      {
        digit = CONVERTHEX(pInputStr[i]);
        val = (val << 4U) + digit;
      }
      else
      {
        return 0U;
      }
      i++;
    }
    if ((i > 2U) && (pInputStr[i] == (uint8_t)'\0'))
    {
      *pIntNum = val;
      res = 1U;
    }
  }
  else
  {
    while ((i < 11U) && (res != 1U))
    {
      if (pInputStr[i] == (uint8_t)'\0')
      {
        *pIntNum = val;
        res = 1U;
      }
      else if (ISVALIDDEC(pInputStr[i]))
      {
        digit = CONVERTDEC(pInputStr[i]);
        if (val > ((UINT32_MAX - digit) / 10U))
        {
          return 0U;
        }
        val = (val * 10U) + digit;
      }
      else
      {
        return 0U;
      }
      i++;
    }
  }
  return res;
}

static HAL_StatusTypeDef ReceivePacket(uint8_t *pData, uint32_t *puLength, uint32_t uTimeout, uint32_t session_begin)
{
  uint32_t crc;
  uint32_t packet_size = 0U;
  HAL_StatusTypeDef status;
  SFU_ErrorStatus eRetStatus;
  uint8_t char1;

  *puLength = 0U;
  (void)SFU_LL_SECU_IWDG_Refresh();

  eRetStatus = SFU_LL_UART_Receive(&char1, 1U, uTimeout);
  if (eRetStatus == SFU_SUCCESS)
  {
    status = HAL_OK;
    switch (char1)
    {
      case SFU_COM_YMODEM_SOH:
        packet_size = SFU_COM_YMODEM_PACKET_SIZE;
        break;
      case SFU_COM_YMODEM_STX:
        packet_size = SFU_COM_YMODEM_PACKET_1K_SIZE;
        break;
      case SFU_COM_YMODEM_EOT:
        break;
      case SFU_COM_YMODEM_CA:
        if ((SFU_LL_UART_Receive(&char1, 1U, uTimeout) == SFU_SUCCESS) && (char1 == SFU_COM_YMODEM_CA))
        {
          packet_size = 2U;
        }
        else
        {
          status = HAL_ERROR;
        }
        break;
      case SFU_COM_YMODEM_ABORT1:
      case SFU_COM_YMODEM_ABORT2:
        status = HAL_BUSY;
        break;
      case SFU_COM_YMODEM_RB:
        (void)SFU_LL_UART_Receive(&char1, 1U, uTimeout);
        (void)SFU_LL_UART_Receive(&char1, 1U, uTimeout);
        packet_size = 3U;
        break;
      case (uint8_t)'i':
      case (uint8_t)'I':
        if (session_begin == 0U)
        {
          SFU_LL_SECU_PrintProtectionReport();
          TRACE("\r\n[SBSFU] recovery: send signed .sfb via Ymodem, 'i'=inspect, 'm'=MPU fault test, 'a'=abort\r\n");
        }
        status = HAL_ERROR;
        break;
      case (uint8_t)'m':
      case (uint8_t)'M':
        if (session_begin == 0U)
        {
          SFU_LL_SECU_RunMpuExercise();
        }
        status = HAL_ERROR;
        break;
      default:
        status = HAL_ERROR;
        break;
    }
    *pData = char1;

    if (packet_size >= SFU_COM_YMODEM_PACKET_SIZE)
    {
      eRetStatus = SFU_LL_UART_Receive(&pData[SFU_COM_YMODEM_PACKET_NUMBER_INDEX],
                                       (uint16_t)(packet_size + SFU_COM_YMODEM_PACKET_OVERHEAD_SIZE), uTimeout);
      if (eRetStatus == SFU_SUCCESS)
      {
        status = HAL_OK;
        if (pData[SFU_COM_YMODEM_PACKET_NUMBER_INDEX] != ((pData[SFU_COM_YMODEM_PACKET_CNUMBER_INDEX]) ^
                                                          SFU_COM_YMODEM_NEGATIVE_BYTE))
        {
          packet_size = 0U;
          status = HAL_ERROR;
        }
        else
        {
          crc = (((uint32_t)pData[packet_size + SFU_COM_YMODEM_PACKET_DATA_INDEX]) << 8U) & 0x0000FF00U;
          crc += pData[packet_size + SFU_COM_YMODEM_PACKET_DATA_INDEX + 1U];
          if (SFU_LL_CRC_Config(SFU_CRC_CONFIG_16BIT) == SFU_SUCCESS)
          {
            if (SFU_LL_CRC_Calculate((uint32_t *)(uint32_t)&pData[SFU_COM_YMODEM_PACKET_DATA_INDEX], packet_size) != crc)
            {
              packet_size = 0U;
              status = HAL_ERROR;
            }
          }
          else
          {
            packet_size = 0U;
            status = HAL_ERROR;
          }
        }
      }
      else
      {
        status = HAL_ERROR;
      }
    }
  }
  else
  {
    status = HAL_ERROR;
  }

  *puLength = packet_size;
  return status;
}

__weak SFU_ErrorStatus SFU_COM_YMODEM_HeaderPktRxCpltCallback(uint32_t uFileSize)
{
  UNUSED(uFileSize);
  return SFU_SUCCESS;
}

__weak SFU_ErrorStatus SFU_COM_YMODEM_DataPktRxCpltCallback(uint8_t *pData, uint32_t uSize)
{
  UNUSED(pData);
  UNUSED(uSize);
  return SFU_SUCCESS;
}

#endif /* SECBOOT_LOADER == SECBOOT_USE_LOCAL_LOADER */
