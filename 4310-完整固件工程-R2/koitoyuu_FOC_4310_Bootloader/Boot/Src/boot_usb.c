/*============================================================================
 * 文件    boot_usb.c    引导程序的 USB 接口
 *
 * 函数索引
 *   BootUsb_Init()                     清空接收索引和发送标志
 *   BootUsb_Pop()                      从环形缓冲取一个字节
 *   BootUsb_Count()                    读取未消费字节数
 *   BootUsb_RxCallback()               将 CDC 收到的字节存入环形缓冲
 *   BootUsb_TxCplt()                   记录发送完成事件
 *   BootUsb_IsReady()                  检查 CDC 是否已配置
 *   BootUsb_Send()                     在超时限制内提交数据并等待完成
 *   BootUsb_SendByte()                 发送单字节应答
 ============================================================================*/

#include "boot_usb.h"
#include "boot.h"
#include "stm32g4xx_hal.h"
#include "usbd_cdc_if.h"
#include <string.h>

/***********************************************************
*  【重要】这两个 extern 是 CubeMX 生成的全局变量：
*    hUsbDeviceFS  —— USB 设备句柄（usbd_cdc_if.c / usbd_core 里定义）
*    CDC_Transmit_FS —— CDC 发送函数（usbd_cdc_if.c 里实现）
*  bootloader 工程的 CubeMX 配置必须和 App 一样：USB_DEVICE + CDC 类。
***********************************************************/
extern USBD_HandleTypeDef hUsbDeviceFS;
extern uint8_t CDC_Transmit_FS(uint8_t *Buf, uint16_t Len);

/* ---- 接收环形缓冲（单生产者：USB 中断；单消费者：主循环）---- */
static uint8_t           s_rx[BOOT_RX_RING_SIZE];
static volatile uint16_t s_rx_w = 0u;      /* 写指针，中断里改 */
static volatile uint16_t s_rx_r = 0u;      /* 读指针，主循环改 */

static volatile uint8_t  s_tx_done = 0u;   /* 发送完成标志，中断置 1 */


/* 函数名  BootUsb_Init()    功能  清空接收索引和发送标志 */
void BootUsb_Init(void)
{
    s_rx_w    = 0u;
    s_rx_r    = 0u;
    s_tx_done = 1u;
}


/* 函数名  BootUsb_Pop()    功能  从环形缓冲取一个字节 */
int BootUsb_Pop(uint8_t *b)
{
    if (b == NULL)                       { return 0; }
    if (s_rx_r == s_rx_w)                { return 0; }   /* 空 */

    *b = s_rx[s_rx_r];
    s_rx_r = (uint16_t)((s_rx_r + 1u) % BOOT_RX_RING_SIZE);
    return 1;
}


/* 函数名  BootUsb_Count()    功能  读取未消费字节数 */
uint16_t BootUsb_Count(void)
{
    uint16_t w = s_rx_w;
    uint16_t r = s_rx_r;

    /* 环形缓冲的"已用长度"：w >= r 时直接减，否则加一圈 */
    return (uint16_t)((w >= r) ? (w - r) : (BOOT_RX_RING_SIZE - r + w));
}


/* 函数名  BootUsb_RxCallback()    功能  将 CDC 收到的字节存入环形缓冲 */
void BootUsb_RxCallback(const uint8_t *buf, uint32_t len)
{
    uint32_t i;
    uint16_t w;

    if (buf == NULL) { return; }

    /* ⚠ 这里在 USB 中断里，必须短。只做 memcpy 级的入队，
     *   不做解析、不碰 Flash。缓冲满了就丢（说明主机发太快，
     *   或者主循环被擦 Flash 卡住 —— 前者上位机应加流控）。 */
    w = s_rx_w;
    for (i = 0u; i < len; i++)
    {
        uint16_t next = (uint16_t)((w + 1u) % BOOT_RX_RING_SIZE);
        if (next == s_rx_r) { break; }        /* 满，丢弃剩余 */
        s_rx[w] = buf[i];
        w = next;
    }
    s_rx_w = w;
}


/* 函数名  BootUsb_TxCplt()    功能  记录发送完成事件 */
void BootUsb_TxCplt(void)
{
    s_tx_done = 1u;
}


/* 函数名  BootUsb_IsReady()    功能  检查 CDC 是否已配置 */
uint8_t BootUsb_IsReady(void)
{
    /* pClassData 在 SET_CONFIGURATION 之前是 NULL */
    if ((hUsbDeviceFS.pClassData == NULL) ||
        (hUsbDeviceFS.dev_state != USBD_STATE_CONFIGURED))
    {
        return 0u;
    }
    return 1u;
}


/* 函数名  BootUsb_Send()    功能  在超时限制内提交数据并等待完成 */
void BootUsb_Send(const uint8_t *buf, uint16_t len)
{
    uint32_t t0;

    if ((buf == NULL) || (len == 0u)) { return; }
    if (BootUsb_IsReady() == 0u)      { return; }   /* 没枚举，直接丢 */

    t0 = HAL_GetTick();

    /* 等上一次发完（正常情况上一次早完了，这里只是保险） */
    while (s_tx_done == 0u)
    {
        if ((HAL_GetTick() - t0) > BOOT_TX_TIMEOUT_MS) { return; }
    }

    s_tx_done = 0u;

    /* CDC_Transmit_FS 返回 BUSY 时重试（主循环里没有并发，正常一次就过） */
    while (CDC_Transmit_FS((uint8_t *)buf, len) != USBD_OK)
    {
        if ((HAL_GetTick() - t0) > BOOT_TX_TIMEOUT_MS)
        {
            s_tx_done = 1u;
            return;
        }
    }

    /* 等发完：数据已经从端点出去了才能复用缓冲区 */
    while (s_tx_done == 0u)
    {
        if ((HAL_GetTick() - t0) > BOOT_TX_TIMEOUT_MS) { return; }
    }
}


/* 函数名  BootUsb_SendByte()    功能  发送单字节应答 */
void BootUsb_SendByte(uint8_t b)
{
    BootUsb_Send(&b, 1u);
}
