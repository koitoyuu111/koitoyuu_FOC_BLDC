/*============================================================================
 * 文件    comm_usb.c    USB CDC 数据收发
 *
 * 函数索引
 *   CommUsb_SetRxHandler()             注册接收字节回调
 *   CommUsb_SetTxDoneHandler()         注册发送完成回调
 *   CommUsb_Init()                     初始化端口状态和中断优先级
 *   CommUsb_Ready()                    检查设备是否完成配置
 *   CommUsb_TxKick()                   尝试提交当前缓冲并切换写入块
 *   CommUsb_Tx()                       追加数据并尝试发送
 *   CommUsb_Poll()                     在主循环续发待处理的数据
 *   CommUsb_TxState()                  读取 CDC 发送状态
 *   CommUsb_TxComplete()               在完成回调中置位并通知上层
 *   CommUsb_RxBytes()                  把接收数据逐字节交给协议层
 ============================================================================*/

#include "comm_usb.h"

#if COMM_EN_USB

#include "usbd_cdc_if.h"
#include "usbd_cdc.h"
#include "usbd_def.h"

#include <string.h>

/* ============================================================================
 *  移植点
 * ==========================================================================*/
#define COMM_USB_TX_BUF_SIZE    (2048u)     /* 单块待发缓冲字节数 */

extern USBD_HandleTypeDef hUsbDeviceFS;

/* ============================================================================
 *  变量组
 * ==========================================================================*/
CommUsb_Stat_t g_usb_stat;

/* 双缓冲：主循环填一块、CDC 发另一块，互不干扰 */
static uint8_t  s_tx_buf[2][COMM_USB_TX_BUF_SIZE];
static uint8_t  s_tx_fill = 0u;         /* 正在填哪一块（只有主循环改） */
static uint16_t s_tx_len  = 0u;         /* 该块已填字节数 */

static Comm_RxByteFn s_rx_fn = 0;
static Comm_DoneFn   s_tx_done_fn = 0;


/* 函数名  CommUsb_SetRxHandler()    功能  注册接收字节回调 */
void CommUsb_SetRxHandler(Comm_RxByteFn fn)     { s_rx_fn = fn; }
/* 函数名  CommUsb_SetTxDoneHandler()    功能  注册发送完成回调 */
void CommUsb_SetTxDoneHandler(Comm_DoneFn fn)   { s_tx_done_fn = fn; }


/* 函数名  CommUsb_Init()    功能  初始化端口状态和中断优先级 */
void CommUsb_Init(void)
{
    s_tx_fill = 0u;
    s_tx_len  = 0u;

    /* USB 中断优先级压到电流环之下。CubeMX 的 NVIC 页对中间件那栏只读，所以在这里设 */
    HAL_NVIC_SetPriority(USB_LP_IRQn, COMM_IRQ_PRIO_USB, 0);
}


/* 函数名  CommUsb_Ready()    功能  检查设备是否完成配置 */
uint8_t CommUsb_Ready(void)
{
    /* pClassData 在 SET_CONFIGURATION 之前是 NULL */
    if ((hUsbDeviceFS.pClassData == NULL) ||
        (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED))
    {
        return 0u;
    }
    return 1u;
}


/* ============================================================================
 *  发送
 * ==========================================================================*/
/* 函数名  CommUsb_TxKick()    功能  尝试提交当前缓冲并切换写入块 */
void CommUsb_TxKick(void)
{
    if (s_tx_len == 0u) { return; }
    if (CommUsb_Ready() == 0u) { return; }   /* 没枚举就攒着，别空转 */

    /* 保护 CDC 提交和缓冲切换，避免在状态更新中途响应完成中断。 */
    HAL_NVIC_DisableIRQ(USB_LP_IRQn);

    if (CDC_Transmit_FS(&s_tx_buf[s_tx_fill][0], s_tx_len) == USBD_OK)
    {
        g_usb_stat.tx_bytes  += s_tx_len;
        g_usb_stat.tx_frames++;

        s_tx_fill ^= 1u;        /* 换另一块继续填 */
        s_tx_len   = 0u;
    }
    /* USBD_BUSY → 保持原状，下一轮再试（数据不丢） */

    HAL_NVIC_EnableIRQ(USB_LP_IRQn);
}

/* 函数名  CommUsb_Tx()    功能  追加数据并尝试发送 */
uint8_t CommUsb_Tx(const uint8_t *p, uint16_t len)
{
    if (p == NULL || len == 0u) { return 0u; }

    if ((uint16_t)(COMM_USB_TX_BUF_SIZE - s_tx_len) < len)
    {
        /* 攒满还没发出去：丢旧保新，绝不阻塞主循环 */
        s_tx_len = 0u;
        g_usb_stat.tx_drop++;
    }

    memcpy(&s_tx_buf[s_tx_fill][s_tx_len], p, len);
    s_tx_len = (uint16_t)(s_tx_len + len);
    g_usb_stat.pending = s_tx_len;

    CommUsb_TxKick();
    return 1u;
}

/* 函数名  CommUsb_Poll()    功能  在主循环续发待处理的数据 */
void CommUsb_Poll(void)
{
    if (g_usb_stat.done_flag != 0u)
    {
        g_usb_stat.done_flag = 0u;
        CommUsb_TxKick();
    }
}

/* 函数名  CommUsb_TxState()    功能  读取 CDC 发送状态 */
uint8_t CommUsb_TxState(void)
{
    USBD_CDC_HandleTypeDef *h;

    if (hUsbDeviceFS.pClassData == NULL) { return 0xFFu; }

    h = (USBD_CDC_HandleTypeDef *)hUsbDeviceFS.pClassData;
    return (h->TxState != 0u) ? 1u : 0u;
}


/* ============================================================================
 *  由 USB 中断调用（只置标志 / 只喂字节，不碰缓冲）
 * ==========================================================================*/
/* 函数名  CommUsb_TxComplete()    功能  在完成回调中置位并通知上层 */
void CommUsb_TxComplete(void)
{
    g_usb_stat.done_flag = 1u;

    if (s_tx_done_fn != 0) { s_tx_done_fn(); }
}

/* 函数名  CommUsb_RxBytes()    功能  把接收数据逐字节交给协议层 */
void CommUsb_RxBytes(const uint8_t *p, uint32_t len)
{
    uint32_t i;

    if (p == NULL || s_rx_fn == 0) { return; }

    for (i = 0u; i < len; i++)
    {
        s_rx_fn(p[i]);
    }
}

#else  /* !COMM_EN_USB —— 端口关闭：只留空桩 */

CommUsb_Stat_t g_usb_stat;

/* 函数名  CommUsb_SetRxHandler()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_SetRxHandler(Comm_RxByteFn fn)     { (void)fn; }
/* 函数名  CommUsb_SetTxDoneHandler()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_SetTxDoneHandler(Comm_DoneFn fn)   { (void)fn; }
/* 函数名  CommUsb_Init()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_Init(void)                         { }
/* 函数名  CommUsb_Ready()    功能  端口关闭时保留的兼容入口 */
uint8_t  CommUsb_Ready(void)                        { return 0u; }
/* 函数名  CommUsb_Tx()    功能  端口关闭时保留的兼容入口 */
uint8_t  CommUsb_Tx(const uint8_t *p, uint16_t len) { (void)p; (void)len; return 0u; }
/* 函数名  CommUsb_Poll()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_Poll(void)                         { }
/* 函数名  CommUsb_TxState()    功能  端口关闭时保留的兼容入口 */
uint8_t  CommUsb_TxState(void)                      { return 0xFFu; }
/* 函数名  CommUsb_TxKick()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_TxKick(void)                       { }
/* 函数名  CommUsb_TxComplete()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_TxComplete(void)                   { }
/* 函数名  CommUsb_RxBytes()    功能  端口关闭时保留的兼容入口 */
void     CommUsb_RxBytes(const uint8_t *p, uint32_t len) { (void)p; (void)len; }

#endif /* COMM_EN_USB */
