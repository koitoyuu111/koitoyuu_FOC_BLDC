#ifndef __COMM_UART_H_
#define __COMM_UART_H_

/* ============================================================================
 *  串口端口（物理层）—— 只负责"搬字节"，不懂协议
 *
 *  特点：
 *    · 初始化完全自包含：时钟 / GPIO / 波特率 / DMA / DMAMUX / NVIC 都在 .c 里配
 *    · 收发全程裸寄存器 + 自己的中断，不调 HAL_UART_IRQHandler、不写 HAL 回调
 *    · 接收：DMA 循环模式 + 空闲中断（IDLE）
 *    · 发送：DMA 普通模式，完成靠 USART 的 TC 中断收尾
 *
 *  移植：只改 comm_uart.c 顶部那一段宏（波特率、引脚、DMA 通道、请求号），
 *        再把 USART1_IRQHandler 改成目标串口的名字。
 * ==========================================================================*/

#include "main.h"
#include "comm_port.h"

/* ---------------- 变量组：串口端口统计 ---------------- */
typedef struct
{
    volatile uint32_t rx_bytes;      /* 累计收到的字节数 */
    volatile uint32_t tx_frames;     /* 成功启动 DMA 的帧数 */
    volatile uint32_t err_cnt;       /* ORE / 帧错 / 噪声 / 校验错 次数 */
} CommUart_Stat_t;

extern CommUart_Stat_t g_uart_stat;

/* ---------------- 接口 ---------------- */

/* 初始化：时钟 + GPIO + 波特率 + DMA + NVIC，一次配全 */
void     CommUart_Init(void);

/* 注册上层回调：收到一个字节 / 一笔发送完成 */
void     CommUart_SetRxHandler(Comm_RxByteFn fn);
void     CommUart_SetTxDoneHandler(Comm_DoneFn fn);

/* 启动一次 DMA 发送。返回 1 = 已启动，0 = 忙或参数非法（调用方自行重试） */
uint8_t  CommUart_Tx(const uint8_t *p, uint16_t len);

/* 1 = 上一笔还没发完 */
uint8_t  CommUart_Busy(void);

/* 强行中止当前发送（卡死自恢复用） */
void     CommUart_Abort(void);

/* 把 DMA 环形缓冲里的新字节全部喂给上层回调，返回本次排空字节数。
 * 正常由空闲中断触发；主循环也可兜底调一次。 */
uint16_t CommUart_RxDrain(void);

#endif /* __COMM_UART_H_ */
