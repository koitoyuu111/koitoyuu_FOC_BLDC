#ifndef __COMM_PORT_H_
#define __COMM_PORT_H_

/* 通信端口抽象层：只定义两样东西 —— 链路选择 + 端口向上层回调的类型。
 * 串口和 USB 各自实现同名接口，上层（vofa.c）不关心具体是哪个外设。 */

#include <stdint.h>

/* 上行链路选择（命令 0x6D） */
#define COMM_LINK_UART      (0u)
#define COMM_LINK_USB       (1u)
#define COMM_LINK_BOTH      (2u)


/* 端口按 COMM_EN_UART 和 COMM_EN_USB 编译。关闭的端口只保留桩函数。
 * 至少启用一条链路，否则下方预处理检查报错。 */
#define COMM_EN_UART        (0)
#define COMM_EN_USB         (1)

#if (!COMM_EN_UART) && (!COMM_EN_USB)
#error "至少保留一个上行端口"
#endif


/* ============================================================================
 *  中断优先级（集中在这里，一眼看清各端口相对电流环的次序）
 *
 *     电流环 ADC1_2 = 抢占 0  最高，一拍都不能丢
 *     USB           = 1       必须低于电流环，否则 Id/Iq 出毛刺
 *     串口 / DMA    = 5       只搬字节，晚一点无所谓
 * ==========================================================================*/
#define COMM_IRQ_PRIO_USB       (1u)
#define COMM_IRQ_PRIO_UART      (5u)


/* 端口 → 上层：收到一个字节 */
typedef void (*Comm_RxByteFn)(uint8_t byte);

/* 端口 → 上层：一笔发送真正完成（DMA 搬完 / USB 回调） */
typedef void (*Comm_DoneFn)(void);

#endif /* __COMM_PORT_H_ */
