#ifndef __BOOT_H_
#define __BOOT_H_

/***********************************************************
*  Bootloader 总配置
*
*  【设计目标】只做三件事：
*    ① 上电判断该跳 App 还是该收固件
*    ② 收固件时：擦 App 区、按块写、整片校验
*    ③ 校验通过后写参数区、重启、跳 App
*  【不做什么】不初始化 ADC/TIM/电机、不跑 FOC、不发波形。
*    bootloader 越小越不容易出错，24 KB 里现在用了约 17.1 KB（余量 6.9 KB）。
*
*  【防砖底线】bootloader 自己所在的 0x08000000~0x08006000 永远不会被本代码擦除。
*    所以"App 区擦了一半断电"的最坏结果是：上电停在 bootloader 等重传，不是砖。
***********************************************************/

#include <stdint.h>

/* ---- Flash 分区（来自 boot_flash.h）---- */
#include "boot_flash.h"

/* ---- 版本（可打印给上位机，方便确认烧的是哪版 boot）---- */
#define BOOT_VERSION_MAJOR      (1u)
#define BOOT_VERSION_MINOR      (0u)

/* ---- 协议常量 ---- */
#define BOOT_BLOCK_SIZE         (1024u)     /* 每帧数据字节数（上位机必须一致）
                                             *
                                             * ★ 2026-11-14 实测对比：
                                             *     1024 B → 61 块，0.23 秒，**258.7 KB/s**（3.8 ms/块）
                                             *      256 B → 242 块，15.78 秒，**3.8 KB/s**（65 ms/块）
                                             *   小块慢了 68 倍。原因是 Windows usbser.sys 对
                                             *   小于某长度的一次 WriteFile 会立即单独发一个 URB，
                                             *   而大写入会被缓冲合并 —— 块越小，URB 开销占比越高。
                                             *   ⇒ 用 1024。
                                             *   ⚠ 1024 块首次失败过一次（CRC NAK），但第二次全成功；
                                             *     疑似 bootloader 刚启动时 USB 不稳，故上位机在
                                             *     收到开始帧 ACK 后额外等 150 ms 再发数据。
                                             *   ⚠ 改这里必须同步改上位机的 BLOCK 常量。 */
#define BOOT_RX_RING_SIZE       (4096u)     /* 接收环形缓冲，要 >= 4 帧，抗 USB 突发 */
#define BOOT_TX_TIMEOUT_MS      (1000u)

/* ---- 超时 ---- */
#define BOOT_OTA_TIMEOUT_MS     (15000u)    /* 15 秒没收到任何有效字节 → 放弃本次升级
                                             *  ⚠ 收数据期间每帧都会重置这个计时，
                                             *    所以它只惩罚"卡住不动"，不惩罚"传得慢" */

/* ---- 应答码 ---- */
#define BOOT_ACK                (0x06u)     /* ACK：收到且校验正确 */
#define BOOT_NAK                (0x15u)     /* NAK：校验错 / 顺序错，请重发 */
#define BOOT_BUSY               (0x13u)     /* 忙：上一帧还在处理 */

/***********************************************************
* @brief  Bootloader 主入口（由 Core/Src/main.c 的 USER CODE BEGIN 2 调用）
*
*  ⚠ 不返回：要么跳 App，要么在 OTA 模式里等固件。
*  ⚠ 调用前必须已经完成 HAL_Init / SystemClock_Config / MX_USB_DEVICE_Init。
***********************************************************/
void Boot_Main(void);


#endif /* __BOOT_H_ */
