#ifndef __BOOT_H_
#define __BOOT_H_

/* boot.h  Bootloader 的分区、升级参数和应答码。
 * 上电按请求标志和应用校验结果决定接收升级或跳转。引导阶段不启动电机控制。 */

#include <stdint.h>

/* ---- Flash 分区（来自 boot_flash.h）---- */
#include "boot_flash.h"

/* ---- 版本（可打印给上位机，方便确认烧的是哪版 boot）---- */
#define BOOT_VERSION_MAJOR      (1u)
#define BOOT_VERSION_MINOR      (0u)

/* ---- 协议常量 ---- */
#define BOOT_BLOCK_SIZE         (1024u)     /* 单帧数据长度上限（字节），不包括帧头、序号、长度和校验。 */
#define BOOT_RX_RING_SIZE       (4096u)     /* 接收环形缓冲容量（字节）。队列预留一个空位区分满和空。 */
#define BOOT_TX_TIMEOUT_MS      (1000u)

/* ---- 超时 ---- */
#define BOOT_OTA_TIMEOUT_MS     (15000u)    /* 等待开始帧和传输期间分别计时。空闲等待按进入协议的时间计算，传输按最近接收时间计算。 */

/* ---- 应答码 ---- */
#define BOOT_ACK                (0x06u)     /* ACK：收到且校验正确 */
#define BOOT_NAK                (0x15u)     /* NAK：校验错 / 顺序错，请重发 */
#define BOOT_BUSY               (0x13u)     /* 保留的忙应答码。 */

/***********************************************************
* @brief  Bootloader 主入口（由 Core/Src/main.c 的 USER CODE BEGIN 2 调用）
*
*  ⚠ 不返回：要么跳 App，要么在 OTA 模式里等固件。
*  ⚠ 调用前必须已经完成 HAL_Init / SystemClock_Config / MX_USB_DEVICE_Init。
***********************************************************/
void Boot_Main(void);


#endif /* __BOOT_H_ */
