/* USER CODE BEGIN Header */
/* CubeMX 生成 — Copyright (c) 2026 STMicroelectronics，License 见组件根目录 */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "usbd_cdc_if.h"

/* USER CODE BEGIN INCLUDE */

/* 端口 → 通信层：发送完成 / 收到字节（实现在 comm_usb.c） */
#include "comm_usb.h"
#include "ota.h"      /* OTA 请求标志 */

/* USER CODE END INCLUDE */

/* Private typedef -----------------------------------------------------------*/
/* Private define ------------------------------------------------------------*/
/* Private macro -------------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* Private variables ---------------------------------------------------------*/

/* USER CODE END PV */

/* Usb device library. */


/* ---- USBD_CDC_IF_Private_TypesDefinitions ---- */

/* USER CODE BEGIN PRIVATE_TYPES */

/* USER CODE END PRIVATE_TYPES */
/* ---- USBD_CDC_IF_Private_Defines ---- */

/* USER CODE BEGIN PRIVATE_DEFINES */
/* USER CODE END PRIVATE_DEFINES */
/* ---- USBD_CDC_IF_Private_Macros ---- */

/* USER CODE BEGIN PRIVATE_MACRO */

/* USER CODE END PRIVATE_MACRO */
/* ---- USBD_CDC_IF_Private_Variables ---- */
/* Create buffer for reception and transmission           */
/* It's up to user to redefine and/or remove those define */
/** Received data over USB are stored in this buffer      */
uint8_t UserRxBufferFS[APP_RX_DATA_SIZE];

/** Data to send over USB CDC are stored in this buffer   */
uint8_t UserTxBufferFS[APP_TX_DATA_SIZE];

/* USER CODE BEGIN PRIVATE_VARIABLES */

/* USER CODE END PRIVATE_VARIABLES */
/* ---- USBD_CDC_IF_Exported_Variables ---- */

extern USBD_HandleTypeDef hUsbDeviceFS;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */
/* ---- USBD_CDC_IF_Private_FunctionPrototypes ---- */

static int8_t CDC_Init_FS(void);
static int8_t CDC_DeInit_FS(void);
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length);
static int8_t CDC_Receive_FS(uint8_t* pbuf, uint32_t *Len);
static int8_t CDC_TransmitCplt_FS(uint8_t *pbuf, uint32_t *Len, uint8_t epnum);

/* USER CODE BEGIN PRIVATE_FUNCTIONS_DECLARATION */

/* USER CODE END PRIVATE_FUNCTIONS_DECLARATION */
USBD_CDC_ItfTypeDef USBD_Interface_fops_FS =
{
  CDC_Init_FS,
  CDC_DeInit_FS,
  CDC_Control_FS,
  CDC_Receive_FS,
  CDC_TransmitCplt_FS
};

/* Private functions ---------------------------------------------------------*/
/* Initializes the CDC media low layer over the FS USB IP */
static int8_t CDC_Init_FS(void)
{
  /* USER CODE BEGIN 3 */
  /* Set Application Buffers */
  USBD_CDC_SetTxBuffer(&hUsbDeviceFS, UserTxBufferFS, 0);
  USBD_CDC_SetRxBuffer(&hUsbDeviceFS, UserRxBufferFS);
  return (USBD_OK);
  /* USER CODE END 3 */
}

/* DeInitializes the CDC media low layer */
static int8_t CDC_DeInit_FS(void)
{
  /* USER CODE BEGIN 4 */
  return (USBD_OK);
  /* USER CODE END 4 */
}

/* Manage the CDC class requests */
static int8_t CDC_Control_FS(uint8_t cmd, uint8_t* pbuf, uint16_t length)
{
  /* USER CODE BEGIN 5 */
  switch(cmd)
  {
    case CDC_SEND_ENCAPSULATED_COMMAND:

    break;

    case CDC_GET_ENCAPSULATED_RESPONSE:

    break;

    case CDC_SET_COMM_FEATURE:

    break;

    case CDC_GET_COMM_FEATURE:

    break;

    case CDC_CLEAR_COMM_FEATURE:

    break;

  /* Line Coding Structure                                                       */

  /* Offset | Field | Size | Value | Description */
  /* 0 | dwDTERate | 4 | Number |Data terminal rate, in bits per second */
  /* 4 | bCharFormat | 1 | Number | Stop bits */
  /* 0 - 1 Stop bit                       */
  /* 1 - 1.5 Stop bits                    */
  /* 2 - 2 Stop bits                      */
  /* 5 | bParityType | 1 | Number | Parity */
  /* 0 - None                             */
  /* 1 - Odd                              */
  /* 2 - Even                             */
  /* 3 - Mark                             */
  /* 4 - Space                            */
  /* 6 | bDataBits | 1 | Number Data bits (5, 6, 7, 8 or 16). */
    case CDC_SET_LINE_CODING:
      /* 主机下发波特率/校验/停止位。CDC 是虚拟串口，这些参数对 USB 传输 */
    break;

    case CDC_GET_LINE_CODING:
      /* 必须回 7 个字节。 */
      if ((pbuf != NULL) && (length >= 7u))
      {
          pbuf[0] = 0x80u;   /* dwDTERate[0] */
          pbuf[1] = 0x84u;   /* dwDTERate[1] */
          pbuf[2] = 0x1Eu;   /* dwDTERate[2] */
          pbuf[3] = 0x00u;   /* dwDTERate[3] → 小端 0x001E8480 = 2,000,000 */
          pbuf[4] = 0x00u;   /* bCharFormat ：0 = 1 个停止位 */
          pbuf[5] = 0x00u;   /* bParityType ：0 = 无校验       */
          pbuf[6] = 0x08u;   /* bDataBits ：8 = 8 数据位 */
      }
      break;

    case CDC_SET_CONTROL_LINE_STATE:

    break;

    case CDC_SEND_BREAK:

    break;

  default:
    break;
  }

  return (USBD_OK);
  /* USER CODE END 5 */
}

/* Data received over USB OUT endpoint are sent over CDC interface */
static int8_t CDC_Receive_FS(uint8_t* Buf, uint32_t *Len)
{
  /* USER CODE BEGIN 6 */

  /* 把收到的字节喂给协议状态机（和 USART1 共用一份）。 */
  CommUsb_RxBytes(Buf, *Len);

  /* 本次 CDC 数据块以 OTA 和 0x01 开头时仅置请求位，停机和写标志由主循环处理。 */
  if ((*Len >= 4u) &&
      (Buf[0] == (uint8_t)'O') && (Buf[1] == (uint8_t)'T') &&
      (Buf[2] == (uint8_t)'A') && (Buf[3] == 0x01u))
  {
      g_ota_req = 1u;               /* 主循环的 Ota_Poll() 会消费 */
  }

  USBD_CDC_SetRxBuffer(&hUsbDeviceFS, &Buf[0]);
  USBD_CDC_ReceivePacket(&hUsbDeviceFS);
  return (USBD_OK);
  /* USER CODE END 6 */
}

/* CDC_Transmit_FS */
uint8_t CDC_Transmit_FS(uint8_t* Buf, uint16_t Len)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 7 */
  USBD_CDC_HandleTypeDef *hcdc = (USBD_CDC_HandleTypeDef*)hUsbDeviceFS.pClassData;

  /* 两道保护，防止在"还没枚举完"时被调用导致 HardFault。 */
  if (hcdc == NULL)
  {
    return USBD_FAIL;
  }
  if (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED)
  {
    return USBD_FAIL;
  }
  if (hcdc->TxState != 0){
    return USBD_BUSY;
  }
  USBD_CDC_SetTxBuffer(&hUsbDeviceFS, Buf, Len);
  result = USBD_CDC_TransmitPacket(&hUsbDeviceFS);
  /* USER CODE END 7 */
  return result;
}

/* CDC_TransmitCplt_FS */
static int8_t CDC_TransmitCplt_FS(uint8_t *Buf, uint32_t *Len, uint8_t epnum)
{
  uint8_t result = USBD_OK;
  /* USER CODE BEGIN 13 */
  UNUSED(Buf);
  UNUSED(Len);
  UNUSED(epnum);

  /* 通知 debug.c 的 USB 上行模块"这一笔发完了"。 */
  CommUsb_TxComplete();
  /* USER CODE END 13 */
  return result;
}

/* USER CODE BEGIN PRIVATE_FUNCTIONS_IMPLEMENTATION */

/* USER CODE END PRIVATE_FUNCTIONS_IMPLEMENTATION */
