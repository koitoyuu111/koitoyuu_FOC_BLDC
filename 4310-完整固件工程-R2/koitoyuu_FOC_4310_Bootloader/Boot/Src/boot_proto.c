/*============================================================================
 * 文件    boot_proto.c    升级协议状态机
 *
 * 函数索引
 *   crc16_ccitt()                      更新帧 CRC16
 *   le32()                             读取小端 32 位整数
 *   le16()                             读取小端 16 位整数
 *   BootProto_Init()                   复位接收状态和超时起点
 *   BootProto_Feed()                   逐字节解析命令与数据帧
 *   BootProto_Run()                    执行擦除、编程、终检和超时判断
 *   BootProto_GetProgress()            按已写长度计算进度百分比
 *   BootProto_IsActive()               查询升级会话是否已开始
 ============================================================================*/

#include "boot_proto.h"
#include "boot.h"
#include "boot_flash.h"
#include "boot_param.h"
#include "boot_usb.h"
#include "stm32g4xx_hal.h"
#include <string.h>

/* boot_proto.c  BootProto_Feed 解析字节并登记待办动作，BootProto_Run 在主循环执行擦写和最终校验。
 * 主机应按帧等待应答，避免连续发送覆盖待处理的数据。 */

/* ---- 帧头 ---- */
#define HDR_O           (0x4Fu)     /* 'O' */
#define HDR_T           (0x54u)     /* 'T' */
#define HDR_A           (0x41u)     /* 'A' */
#define CMD_START       (0x01u)
#define CMD_END         (0x02u)
#define DFRAME_AA       (0xAAu)
#define DFRAME_55       (0x55u)

/* ---- 状态机 ---- */
enum
{
    ST_IDLE = 0,        /* 等 O 或 0xAA */
    ST_DIAG_FE, ST_DIAG_ID, ST_DIAG_TOKEN,
    ST_H_T,             /* 收到 'O'，等 'T' */
    ST_H_A,             /* 收到 'T'，等 'A' */
    ST_H_CMD,           /* 收到 'A'，等 cmd */
    ST_S_LEN,           /* 开始帧：收 4B 长度 */
    ST_S_CRC,           /* 开始帧：收 4B CRC32 */
    ST_D_55,            /* 数据帧：收到 0xAA，等 0x55 */
    ST_D_SEQ,           /* 收 2B 序号 */
    ST_D_N,             /* 收 2B 长度 */
    ST_D_DATA,          /* 收 n B 数据 */
    ST_D_CRC            /* 收 2B CRC16 */
};

/* ---- 状态 ---- */
static uint8_t  s_state;
static uint8_t  s_cnt;                  /* 当前状态已收字节数 */
static uint8_t  s_tmp[4];               /* 小端临时缓冲 */

static uint32_t s_fw_len;               /* 开始帧给的总长 */
static uint32_t s_fw_crc;               /* 开始帧给的整片 CRC32 */
static uint32_t s_recv;                 /* 已写入的字节数 */
static uint32_t s_crc_acc;              /* 整片 CRC32 增量累加 */

static uint16_t s_seq_exp;              /* 期望的下一个序号 */
static uint16_t s_seq_rx;               /* 本帧序号 */
static uint16_t s_n;                    /* 本帧数据长度 */
static uint16_t s_i;                    /* 本帧已收数据 */
static uint16_t s_crc16_rx;             /* 本帧 CRC16 */

static uint8_t  s_buf[BOOT_BLOCK_SIZE]; /* 本帧数据（收齐校验完才写 Flash） */

static uint8_t  s_active;               /* 已收到开始帧 */
static uint8_t  s_done;                 /* 升级完成且校验通过 */
static uint8_t  s_pending_erase;
static uint8_t  s_pending_write;
static uint8_t  s_pending_finish;
static uint32_t s_wait_start;
static uint32_t s_last_ms;              /* 最后一次收到字节的时刻 */


/*==============================================================================
 *  CRC16 / CCITT-FALSE（多项式 0x1021，初值 0xFFFF，不反射，不终值异或）
 *============================================================================*/
/* 函数名  crc16_ccitt()    功能  更新帧 CRC16 */
static uint16_t crc16_ccitt(uint16_t crc, const uint8_t *p, uint32_t n)
{
    uint8_t i;

    while (n-- != 0u)
    {
        crc ^= (uint16_t)((uint16_t)(*p++) << 8);
        for (i = 0u; i < 8u; i++)
        {
            if ((crc & 0x8000u) != 0u) { crc = (uint16_t)((crc << 1) ^ 0x1021u); }
            else                       { crc = (uint16_t)(crc << 1); }
        }
    }
    return crc;
}

/* 函数名  le32()    功能  读取小端 32 位整数 */
static uint32_t le32(const uint8_t *p)
{
    return  (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* 函数名  le16()    功能  读取小端 16 位整数 */
static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}


/*==============================================================================
 *  初始化
 *============================================================================*/
/* 函数名  BootProto_Init()    功能  复位接收状态和超时起点 */
void BootProto_Init(void)
{
    s_state          = ST_IDLE;
    s_cnt            = 0u;
    s_fw_len         = 0u;
    s_fw_crc         = 0u;
    s_recv           = 0u;
    s_crc_acc        = 0xFFFFFFFFu;
    s_seq_exp        = 0u;
    s_seq_rx         = 0u;
    s_n              = 0u;
    s_i              = 0u;
    s_crc16_rx       = 0u;
    s_active         = 0u;
    s_done           = 0u;
    s_pending_erase  = 0u;
    s_pending_write  = 0u;
    s_pending_finish = 0u;
    s_last_ms        = HAL_GetTick();
    s_wait_start     = s_last_ms;
}


/*==============================================================================
 *  逐字节喂入
 *============================================================================*/
/* 函数名  BootProto_Feed()    功能  逐字节解析命令与数据帧 */
void BootProto_Feed(uint8_t b)
{
    /* 仅空闲等待时响应主机 0x6F。升级数据中出现同样字节时不做处理。
     * 查询不会延长升级请求的等待期，不触发擦写，也不更改校验要求。 */
    if (!s_active && !s_pending_erase && s_state == ST_IDLE && b == 0xFFu)
    {
        s_state = ST_DIAG_FE;
        return;
    }
    if (s_state == ST_DIAG_FE || s_state == ST_DIAG_ID)
    {
        if (s_state == ST_DIAG_FE && b == 0xFEu) { s_state = ST_DIAG_ID; return; }
        if (s_state == ST_DIAG_ID && b == 0x6Fu) { s_state = ST_DIAG_TOKEN; s_cnt = 0u; return; }
        s_state = ST_IDLE;
    }
    if (s_state == ST_DIAG_TOKEN)
    {
        s_tmp[s_cnt++] = b;
        if (s_cnt == 4u)
        {
            float query;
            uint32_t token, div;
            uint8_t out[24] = "\n@4310,";
            uint8_t n = 7u;
            s_state = ST_IDLE;
            s_cnt = 0u;
            memcpy(&query, s_tmp, sizeof(query));
            if (!(query >= 1.0f && query <= 999999.0f)) { return; }
            token = (uint32_t)query;
            if ((float)token != query) { return; }
            for (div = 100000u; div > token; div /= 10u) { }
            for (; div; div /= 10u)
            {
                out[n++] = (uint8_t)('0' + token / div);
                token %= div;
            }
            memcpy(out + n, ",255,0,", 7u);
            n += 7u;
            out[n++] = (uint8_t)('0' + BootApp_RejectReason());
            out[n++] = '\n';
            BootUsb_Send(out, n);
        }
        return;
    }
    s_last_ms = HAL_GetTick();

    switch (s_state)
    {
    case ST_IDLE:
        if (b == HDR_O)     { s_state = ST_H_T; }
        else if (b == DFRAME_AA) { s_state = ST_D_55; }
        /* 其它字节直接丢 —— 上位机连接初期的杂散数据不该让状态机卡死 */
        break;

    case ST_H_T:
        s_state = (b == HDR_T) ? ST_H_A : ST_IDLE;
        break;

    case ST_H_A:
        s_state = (b == HDR_A) ? ST_H_CMD : ST_IDLE;
        break;

    case ST_H_CMD:
        if (b == CMD_START)
        {
            s_cnt   = 0u;
            s_state = ST_S_LEN;
        }
        else if (b == CMD_END)
        {
            s_pending_finish = 1u;
            s_state = ST_IDLE;
        }
        else
        {
            s_state = ST_IDLE;
        }
        break;

    case ST_S_LEN:
        s_tmp[s_cnt++] = b;
        if (s_cnt >= 4u)
        {
            s_fw_len = le32(s_tmp);
            s_cnt    = 0u;
            s_state  = ST_S_CRC;
        }
        break;

    case ST_S_CRC:
        s_tmp[s_cnt++] = b;
        if (s_cnt >= 4u)
        {
            s_fw_crc = le32(s_tmp);
            s_cnt    = 0u;
            s_state  = ST_IDLE;

            /* 长度合法性先判，不合法就别浪费擦除时间 */
            if ((s_fw_len == 0u) || (s_fw_len > APP_MAX_SIZE))
            {
                BootUsb_SendByte(BOOT_NAK);
            }
            else
            {
                s_pending_erase = 1u;
            }
        }
        break;

    case ST_D_55:
        s_state = (b == DFRAME_55) ? ST_D_SEQ : ST_IDLE;
        if (s_state == ST_D_SEQ) { s_cnt = 0u; }
        break;

    case ST_D_SEQ:
        s_tmp[s_cnt++] = b;
        if (s_cnt >= 2u)
        {
            s_seq_rx = le16(s_tmp);
            s_cnt    = 0u;
            s_state  = ST_D_N;
        }
        break;

    case ST_D_N:
        s_tmp[s_cnt++] = b;
        if (s_cnt >= 2u)
        {
            s_n   = le16(s_tmp);
            s_cnt = 0u;
            s_i   = 0u;

            if ((s_n == 0u) || (s_n > BOOT_BLOCK_SIZE))
            {
                /* 长度非法：这一帧作废，回 IDLE 等下一帧的 0xAA */
                BootUsb_SendByte(BOOT_NAK);
                s_state = ST_IDLE;
            }
            else
            {
                s_state = ST_D_DATA;
            }
        }
        break;

    case ST_D_DATA:
        s_buf[s_i++] = b;
        if (s_i >= s_n)
        {
            s_cnt   = 0u;
            s_state = ST_D_CRC;
        }
        break;

    case ST_D_CRC:
        s_tmp[s_cnt++] = b;
        if (s_cnt >= 2u)
        {
            uint8_t  hb[4];
            uint16_t crc;

            s_crc16_rx = le16(s_tmp);
            s_cnt      = 0u;
            s_state    = ST_IDLE;

            /* CRC16 覆盖 seq + n + data。
             * ⚠ 这里显式拆字节，不用 &s_seq_rx 强转 —— 那样依赖内存小端序，
             *   换平台或编译器会静默出错，而上位机永远对不上。 */
            hb[0] = (uint8_t)((s_seq_rx      ) & 0xFFu);
            hb[1] = (uint8_t)((s_seq_rx >> 8 ) & 0xFFu);
            hb[2] = (uint8_t)((s_n          ) & 0xFFu);
            hb[3] = (uint8_t)((s_n     >> 8 ) & 0xFFu);

            crc = crc16_ccitt(0xFFFFu, hb, 4u);
            crc = crc16_ccitt(crc, s_buf, (uint32_t)s_n);

            if (crc != s_crc16_rx)
            {
                /* 传输错：让上位机重发同一 seq */
                BootUsb_SendByte(BOOT_NAK);
            }
            else if (s_seq_rx == (uint16_t)(s_seq_exp - 1u))
            {
                /* ★ 幂等：这是"上一帧的 ACK 丢了、上位机重发"的情况。
                 *   已经写过了，直接再 ACK 一次，别重复写 Flash。 */
                BootUsb_SendByte(BOOT_ACK);
            }
            else if (s_seq_rx != s_seq_exp)
            {
                /* 序号跳了：上位机可能漏发，NAK 让它从 seq_exp 重来 */
                BootUsb_SendByte(BOOT_NAK);
            }
            else
            {
                s_pending_write = 1u;       /* 校验和序号都对，排队写 Flash */
            }
        }
        break;

    default:
        s_state = ST_IDLE;
        break;
    }
}


/*==============================================================================
 *  主循环：执行待办的擦除 / 写入 / 收尾
 *============================================================================*/
/* 函数名  BootProto_Run()    功能  执行擦除、编程、终检和超时判断 */
int BootProto_Run(void)
{
    /* ---- ① 开始帧：擦除 App 区（约 0.6 秒）---- */
    if (s_pending_erase != 0u)
    {
        s_pending_erase = 0u;

        if (BootFlash_EraseApp(s_fw_len) != BOOT_OK)
        {
            BootUsb_SendByte(BOOT_NAK);
            return -1;
        }

        s_crc_acc = 0xFFFFFFFFu;
        s_recv    = 0u;
        s_seq_exp = 0u;
        s_active  = 1u;

        BootUsb_SendByte(BOOT_ACK);         /* 擦完才 ACK：上位机此时才开始发数据 */
        return 0;
    }

    /* ---- ② 数据块：写 Flash（约 1 毫秒）---- */
    if (s_pending_write != 0u)
    {
        s_pending_write = 0u;

        if (BootFlash_Write(APP_BASE_ADDR + s_recv, s_buf, (uint32_t)s_n) != BOOT_OK)
        {
            BootUsb_SendByte(BOOT_NAK);
            return -1;
        }

        /* 累计接收流 CRC，最终是否通过由 Flash 回读结果决定。 */
        s_crc_acc = BootCrc32_Update(s_crc_acc, s_buf, (uint32_t)s_n);
        s_recv   += (uint32_t)s_n;
        s_seq_exp++;

        BootUsb_SendByte(BOOT_ACK);
        return 0;
    }

    /* ---- ③ 结束帧：核对长度 + 整片 CRC，写参数区 ---- */
    if (s_pending_finish != 0u)
    {
        uint32_t flash_crc;

        s_pending_finish = 0u;

        /* 先核对实际接收长度，再从 App 起始地址回读指定长度，校验写入后的 CRC32。 */
        if (!s_active || !s_fw_len || s_fw_len > APP_MAX_SIZE || s_recv != s_fw_len)
        {
            BootUsb_SendByte(BOOT_NAK);
            return 0;
        }
        flash_crc = BootCrc32_Calc(APP_BASE_ADDR, s_fw_len);

        if (flash_crc == s_fw_crc)
        {
            /* 参数区记下"这一版固件的长度和 CRC"，方便以后启动前校验 */
            if (BootParam_CommitFw(s_fw_len, s_fw_crc) != BOOT_OK)
            {
                BootUsb_SendByte(BOOT_NAK);
                return 0;
            }
            BootUsb_SendByte(BOOT_ACK);
            s_done = 1u;
        }
        else
        {
            /* 长度或 CRC 不对：**不写参数区**，App 区留着这份半成品也没关系，
             * 因为启动校验会拒绝它，上电会停在 bootloader 等重传 */
            BootUsb_SendByte(BOOT_NAK);
        }
        return 0;
    }

    /* ---- ④ 超时：中途没人发了，放弃本次升级 ---- */
    /* 仅有 OTA 请求但没收到开始帧也必须超时，否则有效 App 永远无法启动。
     * 等待重传的无效 App 由 Boot_Main 再次进入等待，仍须通过原校验。 */
    if (!s_active && !s_done && HAL_GetTick() - s_wait_start >= BOOT_OTA_TIMEOUT_MS)
    {
        return -1;
    }
    if ((s_active != 0u) && (s_done == 0u))
    {
        if ((HAL_GetTick() - s_last_ms) > BOOT_OTA_TIMEOUT_MS)
        {
            return -1;
        }
    }

    return (s_done != 0u) ? 1 : 0;
}


/* 函数名  BootProto_GetProgress()    功能  按已写长度计算进度百分比 */
uint8_t BootProto_GetProgress(void)
{
    if (s_fw_len == 0u) { return 0u; }
    if (s_recv >= s_fw_len) { return 100u; }
    return (uint8_t)((s_recv * 100u) / s_fw_len);
}


/* 函数名  BootProto_IsActive()    功能  查询升级会话是否已开始 */
uint8_t BootProto_IsActive(void)
{
    return s_active;
}
