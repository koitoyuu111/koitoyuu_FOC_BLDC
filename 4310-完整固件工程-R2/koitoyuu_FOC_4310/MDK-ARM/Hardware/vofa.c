#include "vofa.h"

#include <string.h>

/* 命令派发（实现在 vofa_cmd.c，属业务层，故不放进公共头） */
void Vofa_CmdDispatch(uint8_t cmd, float val);
void Vofa_EncoderTestPoll(void);

/* ============================================================================
 *  业务上报变量组（定义在这里，声明在 vofa.h）
 * ==========================================================================*/
volatile uint8_t  VOFA_CalibResult = 0u;
volatile uint8_t  VOFA_CogState    = 0u;
volatile uint8_t  VOFA_CogBad      = 0u;
volatile float    VOFA_CogRaw      = 0.0f;
volatile float    VOFA_CogAmp      = 0.0f;
volatile uint8_t  VOFA_DiagReq     = 0u;
volatile uint8_t  VOFA_ReinitReq   = 0u;


/* ============================================================================
 *  乒乓双缓冲
 *
 *  三块状态变量的不变量：fill ≠ ready ≠ inflight（三者互不相同）
 *    s_tx_buf[0/1]   两块 52 字节的帧缓冲
 *    s_tx_fill       电流环 ISR 正在填的那一块（只有 ISR 改）
 *    s_tx_ready      已填满、等主循环交出去的那一块（0xFF = 没有）
 *    s_tx_inflight   正被 DMA 发送的那一块（0xFF = 空闲）
 *
 *  这样"正在发"和"等着发"的块永远不会被写，主循环不需要关中断去拷快照。
 * ==========================================================================*/
#define VOFA_TX_BUF_NUM     (2u)

static uint8_t          s_tx_buf[VOFA_TX_BUF_NUM][VOFA_TX_FRAME_LEN];
static volatile uint8_t s_tx_ready    = 0xFFu;
static volatile uint8_t s_tx_inflight = 0xFFu;
static uint8_t          s_tx_fill     = 0u;

static uint8_t          s_div_cnt = 0u;     /* 上报分频计数 */
static uint8_t          s_link    = COMM_LINK_USB;

#if COMM_EN_UART
static uint8_t          s_uart_skip   = 0u; /* 串口侧抽发计数 */
static uint32_t         s_inflight_t0 = 0u; /* 串口发送卡死检测时间戳 */
#endif


#if COMM_EN_UART
/* 端口发送完成 → 把块还回去 */
static void VOFA_UartTxDone(void)
{
    s_tx_inflight = 0xFFu;
}
#endif

#if COMM_EN_UART
static void VOFA_OnUartByte(uint8_t b)
{
    /* USB 优先级高于 UART。双链路时，短暂保护两个生产者共用的发布步骤。 */
#if COMM_EN_USB
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
#endif
    Vofa_ProtoRxUartByte(b);
#if COMM_EN_USB
    __set_PRIMASK(mask);
#endif
}
#endif

/* ============================================================================
 *  初始化
 * ==========================================================================*/
/* 主循环在 ADC IRQ 关闭后调用，不干扰命令队列、急停锁存和已提交的传输。 */
void VOFA_DiscardPendingSample(void)
{
    s_tx_ready = 0xFFu;
    s_div_cnt = 0u;
}

void VOFA_Init(void)
{
    /* 1. 各端口独立解析（关掉的端口由空桩吞掉，无副作用） */
#if COMM_EN_UART
    CommUart_SetRxHandler(VOFA_OnUartByte);
    CommUart_SetTxDoneHandler(VOFA_UartTxDone);
#endif
#if COMM_EN_USB
    CommUsb_SetRxHandler(Vofa_ProtoRxByte);
#endif

    /* 2. 端口各自初始化（DMA/NVIC/USB 优先级都在各端口里） */
#if COMM_EN_UART
    CommUart_Init();
#endif
#if COMM_EN_USB
    CommUsb_Init();
#endif

    /* 3. 首帧全 0（含帧尾），让上位机一上电就有合法帧可对齐 */
    for (uint8_t i = 0u; i < VOFA_TX_BUF_NUM; i++)
    {
        memset(&s_tx_buf[i][0], 0, VOFA_CH_NUM * 4u);
        s_tx_buf[i][VOFA_CH_NUM * 4u + 0u] = VOFA_TAIL_0;
        s_tx_buf[i][VOFA_CH_NUM * 4u + 1u] = VOFA_TAIL_1;
        s_tx_buf[i][VOFA_CH_NUM * 4u + 2u] = VOFA_TAIL_2;
        s_tx_buf[i][VOFA_CH_NUM * 4u + 3u] = VOFA_TAIL_3;
    }

    /* 4. 默认链路 = USB（和原 debug.c 一致）。
     * 串口要用就发 0x6D 切过去 —— 不要默认串口：
     * 串口没接线时上位机走 USB 的就一个字节都收不到，看起来像"固件死了"。 */
    s_link = COMM_LINK_USB;

    /* 5. 先用串口把块 0 占住（它正被发出去，ISR 必须去填块 1） */
#if COMM_EN_UART
    s_tx_fill     = 1u;
    s_tx_inflight = 0u;

    if (CommUart_Tx(&s_tx_buf[0][0], VOFA_TX_FRAME_LEN) == 0u)
    {
        s_tx_inflight = 0xFFu;
        s_tx_fill     = 0u;
    }
#else
    s_tx_fill     = 0u;
    s_tx_inflight = 0xFFu;
#endif
}


/* ============================================================================
 *  上行：电流环中断里按需分频 + 发布
 * ==========================================================================*/
uint8_t VOFA_NeedFrame(void)
{
    if (++s_div_cnt < VOFA_DIV)
    {
        return 0u;
    }
    s_div_cnt = 0u;

    /* 两块都空着才需要组装：ready 已被主循环取走、inflight 已发完 */
    if ((s_tx_ready == 0xFFu) && (s_tx_inflight == 0xFFu))
    {
        return 1u;
    }
    return 0u;
}

void VOFA_PushNow(const float *ch)
{
    Vofa_ProtoBuildFrame(&s_tx_buf[s_tx_fill][0], ch);
    s_tx_ready = s_tx_fill;
    s_tx_fill ^= 1u;
}

void VOFA_Push(const float *ch)
{
    if (VOFA_NeedFrame() != 0u)
    {
        VOFA_PushNow(ch);
    }
}


/* ============================================================================
 *  链路选择
 * ==========================================================================*/
void VOFA_SetLink(uint8_t link)
{
    if (link > COMM_LINK_BOTH) { link = COMM_LINK_UART; }

    /* 被关掉的端口不能选，自动落到可用那个 */
#if !COMM_EN_UART
    link = COMM_LINK_USB;
#elif !COMM_EN_USB
    link = COMM_LINK_UART;
#endif

    s_link = link;

#if COMM_EN_UART
    /* 切通道时清抽发计数，否则接着上一轮相位，刚切过去可能先丢几帧 */
    s_uart_skip = 0u;
#endif

    /* 仅改变上行链路，保留各接收端已收到的半帧。 */
}

uint8_t VOFA_GetLink(void)
{
    return s_link;
}


/* ============================================================================
 *  主循环：提交待发帧 + 派发命令
 * ==========================================================================*/
void VOFA_Poll(void)
{
    uint8_t cmd, ready;
    float val;
    uint32_t mask;

    /* 每轮处理一条，后台状态机及 OTA 不会被连续命令饿死。
     * 仅保护取出快照的数条操作，绝不关中断执行业务、I2C 或 Flash。 */
    Vofa_EncoderTestPoll();
    if (Vofa_ProtoHasCmd())
    {
        mask = __get_PRIMASK();
        __disable_irq();
        ready = Vofa_ProtoTakeCmd(&cmd, &val);
        __set_PRIMASK(mask);
        if (ready != 0u) { Vofa_CmdDispatch(cmd, val); }
    }

#if COMM_EN_UART
    /* ---- 0a. 串口发送卡死自恢复 ---- */
    if (s_tx_inflight != 0xFFu)
    {
        if (s_inflight_t0 == 0u)
        {
            s_inflight_t0 = HAL_GetTick();
        }
        else if ((HAL_GetTick() - s_inflight_t0) > 20u)
        {
            CommUart_Abort();
            s_tx_inflight = 0xFFu;
            s_inflight_t0 = 0u;
        }
    }
    else
    {
        s_inflight_t0 = 0u;
    }
#endif

#if COMM_EN_USB
    /* ---- 0b. USB：上一笔发完了 → 重新提交 ---- */
    CommUsb_Poll();
#endif

    /* ---- 1. 有填满的帧、且没有块在发 → 按链路交出去 ---- */
    if ((s_tx_ready != 0xFFu) && (s_tx_inflight == 0xFFu))
    {
        uint8_t b = s_tx_ready;

        /* 顺序不能换：先声明"这块在发"，再清 ready。
         * 反过来的话中间被 ISR 插进来，它会以为两块都空、去填正在发的块 → 波形撕裂 */
        s_tx_inflight = b;
        s_tx_ready    = 0xFFu;

#if COMM_EN_UART
        if (s_link != COMM_LINK_USB)
        {
            /* 串口限速：VOFA_DIV 是按 USB 定的，2 Mbps 吃不下那么高帧率。
             * 每 VOFA_UART_SKIP 帧真发一帧，其余原地丢弃 —— 丢的也要把块还回去 */
            if (++s_uart_skip >= VOFA_UART_SKIP)
            {
                s_uart_skip = 0u;

                if (CommUart_Tx(&s_tx_buf[b][0], VOFA_TX_FRAME_LEN) == 0u)
                {
                    s_tx_inflight = 0xFFu;      /* 没发出去：还块，下轮再试 */
                }
            }
            else
            {
                s_tx_inflight = 0xFFu;          /* 本帧不发串口 */
            }
        }
        else
#endif
        {
            s_tx_inflight = 0xFFu;              /* 不用串口（或串口已关闭） */
        }

#if COMM_EN_USB
        if (s_link != COMM_LINK_UART)
        {
            (void)CommUsb_Tx(&s_tx_buf[b][0], VOFA_TX_FRAME_LEN);
        }
#endif
    }

}
