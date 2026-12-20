/* USER CODE BEGIN Header */
/* CubeMX 生成 — Copyright (c) 2026 STMicroelectronics，License 见组件根目录 */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/

#ifndef __USBD_CDC_IF_H__
#define __USBD_CDC_IF_H__

#ifdef __cplusplus
 extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "usbd_cdc.h"

/* USER CODE BEGIN INCLUDE */

/* USER CODE END INCLUDE */

/* For Usb device. */

/* ---- USBD_CDC_IF ---- */

/* ---- USBD_CDC_IF_Exported_Defines ---- */
/* Define size for the receive and transmit buffer over CDC */
#define APP_RX_DATA_SIZE  1024
#define APP_TX_DATA_SIZE  1024
/* USER CODE BEGIN EXPORTED_DEFINES */

/* USER CODE END EXPORTED_DEFINES */
/* ---- USBD_CDC_IF_Exported_Types ---- */

/* USER CODE BEGIN EXPORTED_TYPES */

/* USER CODE END EXPORTED_TYPES */
/* ---- USBD_CDC_IF_Exported_Macros ---- */

/* USER CODE BEGIN EXPORTED_MACRO */

/* USER CODE END EXPORTED_MACRO */
/* ---- USBD_CDC_IF_Exported_Variables ---- */

/** CDC Interface callback. */
extern USBD_CDC_ItfTypeDef USBD_Interface_fops_FS;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */
/* ---- USBD_CDC_IF_Exported_FunctionsPrototype ---- */

uint8_t CDC_Transmit_FS(uint8_t* Buf, uint16_t Len);

/* USER CODE BEGIN EXPORTED_FUNCTIONS */

/* USER CODE END EXPORTED_FUNCTIONS */
#ifdef __cplusplus
}
#endif

#endif /* __USBD_CDC_IF_H__ */

