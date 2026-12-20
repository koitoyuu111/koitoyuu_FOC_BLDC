#ifndef __VOFA_PROTO_H_
#define __VOFA_PROTO_H_

/* ============================================================================
 *  VOFA+ 协议层 —— 纯逻辑，不依赖任何外设 / HAL
 *
 *  上行 JustFloat：N×float32（小端）+ 帧尾 00 00 80 7F
 *  下行定长命令：  FF FE <cmd_id:u8> <value:float32>
 *
 *  这一层只要"字节进、字节出"，换 MCU / 换链路（串口、USB、CAN、网口）都不用改。
 * ==========================================================================*/

#include <stdint.h>

/* ---------------- 帧格式常量 ---------------- */
#define VOFA_CH_NUM         (12u)                       /* 通道数，上位机必须一致 */
#define VOFA_TX_FRAME_LEN   (VOFA_CH_NUM * 4u + 4u)     /* 52 字节 */
#define VOFA_RX_FRAME_LEN   (1u + 4u)                   /* cmd_id + float = 5 字节 */

#define VOFA_HEAD_0         (0xFFu)
#define VOFA_HEAD_1         (0xFEu)

#define VOFA_TAIL_0         (0x00u)
#define VOFA_TAIL_1         (0x00u)
#define VOFA_TAIL_2         (0x80u)
#define VOFA_TAIL_3         (0x7Fu)

/* float ↔ 字节 联合体（避免指针强转，见 BuildFrame 说明） */
typedef union
{
    float   fdata;
    uint8_t cdata[4];
} VOFA_Float4;

/* ---------------- 变量组：协议层 ---------------- */
typedef struct
{
    volatile uint8_t  cmd_id;      /* 最近解析出的命令号 */
    volatile uint32_t overflow;    /* 队满，丢弃未执行的批次并请求停止 */
    volatile uint32_t discarded;   /* 停止优先丢弃的普通命令 */
    volatile uint32_t cmd_cnt;     /* 累计合法命令条数 */
    volatile uint32_t err_cnt;     /* 累计非法字节 / 半截帧数 */
} Vofa_Proto_t;

extern Vofa_Proto_t g_vofa_proto;

/* ---------------- 接口 ---------------- */

/* 主循环取命令和重置时须与接收中断互斥。停止命令独立于 FIFO。 */
#define VOFA_QUEUE_CAPACITY   16u
#define VOFA_STOP_ID          0x02u
#define VOFA_ESTOP_ID         0xFFu
uint8_t Vofa_ProtoStopPending(void);
uint8_t Vofa_ProtoHasCmd(void);
void    Vofa_ProtoRxUartByte(uint8_t b);
void    Vofa_ProtoRxByte(uint8_t b);

/* 复位解析状态机（链路重连 / 出错恢复时用） */
void    Vofa_ProtoRxReset(void);

/* 取一条已解析的命令。返回 1 = 取到；0 = 没有 */
uint8_t Vofa_ProtoTakeCmd(uint8_t *cmd_id, float *value);

/* 组一帧上行数据：dst 至少 VOFA_TX_FRAME_LEN 字节 */
void    Vofa_ProtoBuildFrame(uint8_t *dst, const float *ch);

#endif /* __VOFA_PROTO_H_ */
