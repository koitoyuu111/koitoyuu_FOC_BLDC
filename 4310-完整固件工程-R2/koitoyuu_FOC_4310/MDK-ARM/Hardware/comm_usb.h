#ifndef __COMM_USB_H_
#define __COMM_USB_H_

/* ============================================================================
 *  USB CDC 端口（物理层）—— 只负责"搬字节"，不懂协议
 *
 *  职责：枚举检查 / 双缓冲攒帧 / 提交给 CDC / 完成回调重提 / 收字节转发
 *  不负责：帧格式、分频、命令解析（都在 vofa*.c）
 *
 *  移植：换 USB 类（CDC→HID/自定类）只改 comm_usb.c 里的 CDC_xxx 调用。
 * ==========================================================================*/

#include "main.h"
#include "comm_port.h"

/* ---------------- 变量组：USB 端口统计 ---------------- */
typedef struct
{
    volatile uint32_t tx_bytes;      /* 累计交给 CDC 的字节数 */
    volatile uint32_t tx_frames;     /* 累计提交次数 */
    volatile uint32_t tx_drop;       /* 缓冲攒满丢块次数（持续增长 = 超载） */
    volatile uint16_t pending;       /* 当前待发缓冲里攒了多少字节 */
    volatile uint8_t  done_flag;     /* 中断置 1 = 上一笔发完了 */
} CommUsb_Stat_t;

extern CommUsb_Stat_t g_usb_stat;

/* ---------------- 接口 ---------------- */

void     CommUsb_Init(void);

void     CommUsb_SetRxHandler(Comm_RxByteFn fn);
void     CommUsb_SetTxDoneHandler(Comm_DoneFn fn);

/* 1 = 已枚举完成、可以发数据 */
uint8_t  CommUsb_Ready(void);

/* 追加一帧到待发缓冲并尝试立刻提交。返回 1 = 已入队（不代表已发出） */
uint8_t  CommUsb_Tx(const uint8_t *p, uint16_t len);

/* 主循环调用：处理"上一笔发完了"标志，重新提交下一块 */
void     CommUsb_Poll(void);

/* 发送端点状态：0xFF 未枚举 / 1 有一笔在发 / 0 空闲 */
uint8_t  CommUsb_TxState(void);

/* 立即尝试提交（内部用，也可外部强制触发） */
void     CommUsb_TxKick(void);

/* ---------------- 由 USB 中断调用（usbd_cdc_if.c）---------------- */
void     CommUsb_TxComplete(void);                        /* CDC_TransmitCplt_FS */
void     CommUsb_RxBytes(const uint8_t *p, uint32_t len); /* CDC_Receive_FS */

#endif /* __COMM_USB_H_ */
