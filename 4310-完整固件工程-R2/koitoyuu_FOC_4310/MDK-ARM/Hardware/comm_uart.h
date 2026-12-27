#ifndef __COMM_UART_H_
#define __COMM_UART_H_

/* comm_uart.h  可选的 USART 传输层，当前由 COMM_EN_UART 控制。
 * 启用后用循环 DMA 接收，以 IDLE 触发消费，发送由 DMA 搬运，TC 中断收尾。 */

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
