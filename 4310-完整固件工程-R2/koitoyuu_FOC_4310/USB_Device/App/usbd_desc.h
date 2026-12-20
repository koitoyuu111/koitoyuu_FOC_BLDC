/* USER CODE BEGIN Header */
/* CubeMX 生成 — Copyright (c) 2026 STMicroelectronics，License 见组件根目录 */
/* USER CODE END Header */

/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __USBD_DESC__C__
#define __USBD_DESC__C__

#ifdef __cplusplus
 extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include "usbd_def.h"

/* USER CODE BEGIN INCLUDE */

/* USER CODE END INCLUDE */


/* ---- USBD_DESC ---- */

/* ---- USBD_DESC_Exported_Constants ---- */
#define         DEVICE_ID1          (UID_BASE)
#define         DEVICE_ID2          (UID_BASE + 0x4)
#define         DEVICE_ID3          (UID_BASE + 0x8)

#define         USB_SIZ_STRING_SERIAL       0x1A

/* USER CODE BEGIN EXPORTED_CONSTANTS */

/* USER CODE END EXPORTED_CONSTANTS */
/* ---- USBD_DESC_Exported_Defines ---- */

/* USER CODE BEGIN EXPORTED_DEFINES */

/* USER CODE END EXPORTED_DEFINES */
/* ---- USBD_DESC_Exported_TypesDefinitions ---- */

/* USER CODE BEGIN EXPORTED_TYPES */

/* USER CODE END EXPORTED_TYPES */
/* ---- USBD_DESC_Exported_Macros ---- */

/* USER CODE BEGIN EXPORTED_MACRO */

/* USER CODE END EXPORTED_MACRO */
/* ---- USBD_DESC_Exported_Variables ---- */

extern USBD_DescriptorsTypeDef     CDC_Desc;

/* USER CODE BEGIN EXPORTED_VARIABLES */

/* USER CODE END EXPORTED_VARIABLES */
/* ---- USBD_DESC_Exported_FunctionsPrototype ---- */

/* USER CODE BEGIN EXPORTED_FUNCTIONS */

/* USER CODE END EXPORTED_FUNCTIONS */
#ifdef __cplusplus
}
#endif

#endif /* __USBD_DESC__C__ */

