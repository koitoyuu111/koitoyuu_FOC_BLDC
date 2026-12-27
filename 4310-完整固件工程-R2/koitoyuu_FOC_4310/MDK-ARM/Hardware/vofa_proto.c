/*============================================================================
 * 文件    vofa_proto.c    命令解析和浮点组帧
 *
 * 函数索引
 *   Vofa_ProtoStopPending()            检查独立停止请求
 *   Vofa_ProtoHasCmd()                 查询是否有命令等待处理
 *   Vofa_Publish()                     优先发布停止请求并校验普通命令
 *   Vofa_Parse()                       推进单个接收器的字节状态机
 *   Vofa_ProtoRxByte()                 解析 USB 输入
 *   Vofa_ProtoRxUartByte()             解析 UART 输入
 *   Vofa_ProtoRxReset()                重置接收状态
 *   Vofa_ProtoTakeCmd()                取出优先停止命令或队首命令
 *   Vofa_ProtoBuildFrame()             按 JustFloat 布局填充一帧
 ============================================================================*/

#include "vofa_proto.h"

#include <string.h>

/* ============================================================================
 *  变量组
 * ==========================================================================*/
Vofa_Proto_t g_vofa_proto;

/* 每个接收端独立拼帧，只有收齐的参数才能发布。两个端口共用执行顺序。 */
typedef struct
{
    uint8_t state;
    uint8_t id;
    uint8_t count;
    uint8_t discard;
    VOFA_Float4 value;
} Vofa_Rx;

typedef struct
{
    uint8_t id;
    float value;
} Vofa_Command;

static Vofa_Rx s_usb, s_uart;
static Vofa_Command s_queue[VOFA_QUEUE_CAPACITY];
static uint8_t s_head;
static volatile uint8_t s_count;
static volatile uint8_t s_stop;

/* 函数名  Vofa_ProtoStopPending()    功能  检查独立停止请求 */
uint8_t Vofa_ProtoStopPending(void)
{
    return s_stop;
}

/* 函数名  Vofa_ProtoHasCmd()    功能  查询是否有命令等待处理 */
uint8_t Vofa_ProtoHasCmd(void)
{
    return (uint8_t)(s_stop != 0u || s_count != 0u);
}

/* 函数名  Vofa_Publish()    功能  优先发布停止请求并校验普通命令 */
static void Vofa_Publish(const Vofa_Rx *rx)
{
    uint32_t bits;
    uint8_t slot;
    g_vofa_proto.cmd_id = rx->id;
    if ((rx->id == VOFA_ESTOP_ID) || (rx->id == VOFA_STOP_ID))
    {
        /* 停止不依赖参数、队列余量或主循环。急停不能被普通停止降级。 */
        if (s_stop != VOFA_ESTOP_ID) { s_stop = rx->id; }
        g_vofa_proto.cmd_cnt++;
        return;
    }

    /* 协议固定 IEEE754 binary32，直接检查指数，避免 fast-math 消去 NaN 比较。 */
    memcpy(&bits, rx->value.cdata, sizeof(bits));
    if ((bits & 0x7F800000u) == 0x7F800000u)
    {
        g_vofa_proto.err_cnt++;
        return;
    }
    if (s_stop != 0u || rx->discard != 0u)
    {
        g_vofa_proto.discarded++;
        return;
    }
    if (s_count == VOFA_QUEUE_CAPACITY)
    {
        /* 队满不能悄悄漏掉切模式后继续执行启动。 */
        s_stop = VOFA_STOP_ID;
        g_vofa_proto.overflow++;
        g_vofa_proto.discarded++;
        return;
    }
    slot = (uint8_t)((s_head + s_count) % VOFA_QUEUE_CAPACITY);
    s_queue[slot].id = rx->id;
    s_queue[slot].value = rx->value.fdata;
    s_count++;
    g_vofa_proto.cmd_cnt++;
}

/* 函数名  Vofa_Parse()    功能  推进单个接收器的字节状态机 */
static void Vofa_Parse(Vofa_Rx *rx, uint8_t b)
{
    switch (rx->state)
    {
        case 0:
            if (b == VOFA_HEAD_0)
            {
                rx->discard = 0u;
                rx->state = 1u;
            }
            break;
        case 1:
            if (b == VOFA_HEAD_1) { rx->state = 2u; }
            else
            {
                rx->state = (b == VOFA_HEAD_0) ? 1u : 0u;
                g_vofa_proto.err_cnt++;
            }
            break;
        case 2:
            rx->id = b;
            rx->count = 0u;
            rx->state = 3u;
            break;
        default:
            rx->value.cdata[rx->count++] = b;
            if (rx->count == sizeof(rx->value.cdata))
            {
                Vofa_Publish(rx);
                rx->state = 0u;
            }
            break;
    }
}

/* 函数名  Vofa_ProtoRxByte()    功能  解析 USB 输入 */
void Vofa_ProtoRxByte(uint8_t b)     { Vofa_Parse(&s_usb, b); }
/* 函数名  Vofa_ProtoRxUartByte()    功能  解析 UART 输入 */
void Vofa_ProtoRxUartByte(uint8_t b) { Vofa_Parse(&s_uart, b); }

/* 函数名  Vofa_ProtoRxReset()    功能  重置接收状态 */
void Vofa_ProtoRxReset(void)
{
    s_usb.state = s_uart.state = 0u;
}

/* 函数名  Vofa_ProtoTakeCmd()    功能  取出优先停止命令或队首命令 */
uint8_t Vofa_ProtoTakeCmd(uint8_t *cmd_id, float *value)
{
    if (s_stop != 0u)
    {
        if (cmd_id != 0) { *cmd_id = s_stop; }
        if (value != 0) { *value = 0.0f; }
        g_vofa_proto.discarded += s_count;
        /* 已经开始的半帧也属于停机前的批次。继续解析到帧尾以免漏掉急停。 */
        s_usb.discard = (uint8_t)(s_usb.state != 0u);
        s_uart.discard = (uint8_t)(s_uart.state != 0u);
        s_count = 0u;
        s_stop = 0u;
        return 1u;
    }
    if (s_count == 0u) { return 0u; }
    if (cmd_id != 0) { *cmd_id = s_queue[s_head].id; }
    if (value != 0) { *value = s_queue[s_head].value; }
    s_head = (uint8_t)((s_head + 1u) % VOFA_QUEUE_CAPACITY);
    s_count--;
    return 1u;
}


/* ============================================================================
 *  上行组帧
 *
 *  用 memcpy 而不是 float 指针强转：目标缓冲是 uint8_t 数组、对齐只有 1，
 *  Cortex-M4 上按 float 访问可能触发非对齐访问异常。
 * ==========================================================================*/
/* 函数名  Vofa_ProtoBuildFrame()    功能  按 JustFloat 布局填充一帧 */
void Vofa_ProtoBuildFrame(uint8_t *dst, const float *ch)
{
    if (dst == 0 || ch == 0) { return; }

    memcpy(dst, ch, VOFA_CH_NUM * 4u);

    dst[VOFA_CH_NUM * 4u + 0u] = VOFA_TAIL_0;
    dst[VOFA_CH_NUM * 4u + 1u] = VOFA_TAIL_1;
    dst[VOFA_CH_NUM * 4u + 2u] = VOFA_TAIL_2;
    dst[VOFA_CH_NUM * 4u + 3u] = VOFA_TAIL_3;
}
