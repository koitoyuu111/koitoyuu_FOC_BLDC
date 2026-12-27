#ifndef __VOFA_H_
#define __VOFA_H_

/* 统一调参、编码器、位置诊断与交付版本，独立于 Flash 记录格式。 */
#define KOITOYUU_APP_VERSION 30501u
/* 同一 App 协议版本下的工程构建号。上位机按 30501 进行严格匹配。 */
#define KOITOYUU_APP_BUILD 2u

/* ============================================================================
 *  VOFA 通信总入口（调度层）
 *
 *  分工：
 *    comm_uart.c  —— 串口物理层：搬字节
 *    comm_usb.c   —— USB 物理层：搬字节
 *    vofa_proto.c —— 协议层：帧格式、解析、组帧（零硬件依赖）
 *    vofa.c       —— 本文件对应层：分频、乒乓缓冲、按链路分发
 *    vofa_cmd.c   —— 命令派发（业务层）
 *
 *  对外只需要这三个函数：Init / Push（中断）/ Poll（主循环）。
 * ==========================================================================*/

#include "main.h"
#include "comm_port.h"
#include "comm_uart.h"
#include "comm_usb.h"
#include "vofa_proto.h"


/* ============================================================================
 *  一、上行节奏
 * ==========================================================================*/

/* 上报分频：帧率 = 电流环频率 / VOFA_DIV */
#define VOFA_DIV            (4)

/* 串口侧硬限速（Hz），超出直接丢帧，USB 不受影响 */
#define VOFA_UART_MAX_HZ    (2900u)

#if (VOFA_DIV) < 1
#error "VOFA_DIV 必须 >= 1"
#endif

#define VOFA_UART_RATE_HZ   (20000u / VOFA_DIV)                 /* 抽发前帧率 */
#define VOFA_UART_SKIP      ((uint8_t)((VOFA_UART_RATE_HZ + VOFA_UART_MAX_HZ - 1u) / VOFA_UART_MAX_HZ))

/* 链路选择别名（历史名字保留，实现见 comm_port.h） */
#define VOFA_LINK_UART      COMM_LINK_UART
#define VOFA_LINK_USB       COMM_LINK_USB
#define VOFA_LINK_BOTH      COMM_LINK_BOTH


/* ============================================================================
 *  二、下行命令表（上位机 → 板子）
 *      帧格式：FF FE <cmd_id> <float32>，定长 7 字节
 * ==========================================================================*/
enum VOFA_CmdId
{
    CMD_START           = 0x01,     /* 启动 */
    CMD_STOP            = VOFA_STOP_ID,     /* 停止 */
    CMD_IDLE            = 0x03,     /* 空闲模式 */
    CMD_OPENLOOP        = 0x04,     /* 开环模式 */
    CMD_CALIB           = 0x05,     /* 电流零点校准 */
    CMD_OL_RESET        = 0x06,     /* 复位开环流程 */
    CMD_CURRENT         = 0x07,     /* 电流环模式 */
    CMD_SPD_MODE        = 0x08,     /* 速度环模式 */
    CMD_POS_MODE        = 0x09,     /* 位置环模式 */

    CMD_OL_FREQ         = 0x10,     /* 开环电频率 Hz */
    CMD_OL_ACCEL        = 0x11,     /* 开环升频斜率 Hz/s */
    CMD_OL_ALIGN_I      = 0x12,     /* 对齐电流 A */
    CMD_OL_BOOST_V      = 0x13,     /* V/F 低频补偿电压 V */
    CMD_OL_KVF          = 0x14,     /* V/F 斜率 V/Hz */
    CMD_OL_RPM          = 0x15,     /* 开环目标转速 rpm */

    CMD_ID_TGT          = 0x20,     /* Id 目标 A */
    CMD_IQ_TGT          = 0x21,     /* Iq 目标 A */

    CMD_ENC_EN          = 0x30,     /* 编码器使能 >=0.5 开 */
    CMD_VOFA_GRP        = 0x31,     /* 显示组 0=VF 1=IF 2=电流 3=速度 4=位置 5=无感 6=校准 7=齿槽 8=参数辨识 9=齿槽对照 10=编码器诊断 11=位置诊断 */
    CMD_SPD_EN          = 0x32,     /* 速度外环开关 */
    CMD_ENC_WIN         = 0x33,     /* 转速低通截止 Hz */
    CMD_ANG_KP          = 0x34,     /* 角度环 P: rpm/rad */
    CMD_ANG_TH          = 0x35,     /* 角度环启用阈值 rpm */
    CMD_ANG_LIM         = 0x36,     /* 角度环输出限幅 rpm */
    CMD_COG_EN          = 0x37,     /* 齿槽前馈开关 */
    CMD_COG_CAL         = 0x38,     /* 一键测齿槽表 */
    CMD_COG_ERASE       = 0x39,     /* 擦除齿槽表 */

    CMD_CUR_KP          = 0x40,     /* 电流环 Kp V/A */
    CMD_CUR_KI          = 0x41,     /* 电流环 Ki V/A */
    CMD_CUR_ANG         = 0x42,     /* 角度源 0=开环积分 1=编码器 */
    CMD_CUR_RESET       = 0x43,     /* 清电流环积分 */
    CMD_CUR_BW          = 0x44,     /* 电流环带宽 Hz */
    CMD_CUR_DAMPING     = 0x45,     /* 停机设置电流参考平滑 */
    CMD_SPD_KP          = 0x46,     /* 速度环 P: A/rpm */
    CMD_SPD_KI          = 0x47,     /* 速度环 I: A/(rpm·s) */

    CMD_CALIB_SAVE      = 0x50,     /* 校准存 Flash */
    CMD_CALIB_ERASE     = 0x51,     /* 擦除校准 */
    CMD_CALIB_AUTO      = 0x54,     /* 一键全自动标定 */
    CMD_SET_THETA_OFF   = 0x56,     /* 电角度零点 rad */
    CMD_POS_TGT         = 0x57,     /* 位置目标 rad */
    CMD_POS_EN          = 0x58,     /* 切换位置/速度模式，启动另发 0x01 */
    CMD_POS_KP          = 0x59,     /* 位置环 P: rpm/rad */
    CMD_POS_VMAX        = 0x5A,     /* 位置环限速 rpm */
    CMD_SMO_EN          = 0x5B,     /* SMO 观测器开关 */
    CMD_SMO_ZERO        = 0x5C,     /* SMO 零偏校准 */
    CMD_IDENTIFY        = 0x5D,     /* Rs/Ls 在线辨识 */
    CMD_SET_DC          = 0x5E,     /* 母线电压 V */
    CMD_ENC_DIR         = 0x5F,     /* 编码器方向 ±1 */

    CMD_STSPIN_STAT     = 0x60,     /* 驱动故障状态 */
    CMD_CLEAR_FAULT     = 0x61,     /* 仅停机且参数为 1 时清驱动故障 */
    CMD_DIAG_QUERY      = 0x62,     /* 只读详细启动/驱动/复位诊断（不切组、不解急停） */
    CMD_IF_START        = 0x63,     /* I/F 强拖启动 */
    CMD_IF_RPM          = 0x64,     /* I/F 目标转速 rpm */
    CMD_IF_STOP         = 0x65,     /* I/F 退出 */
    CMD_SL_SPEED        = 0x66,     /* 无感速度环 */
    CMD_SL_CLOSE        = 0x67,     /* 切 SMO 闭环 */
    CMD_IF_IQ           = 0x68,     /* I/F q 轴电流 A */
    CMD_IF_ACC          = 0x69,     /* I/F 升频斜率 rpm/s */
    CMD_PLL_KP          = 0x6A,     /* PLL Kp 阻尼 */
    CMD_PLL_KI          = 0x6B,     /* PLL Ki 带宽 */
    CMD_SL_AUTO         = 0x6C,     /* 无感自动切换开关 */
    CMD_VOFA_LINK       = 0x6D,     /* 上行通道 0=串口 1=USB 2=两者 */
    CMD_STATUS_QUERY    = 0x6E,     /* USB 应答含查询号、模式与实际状态 */
    CMD_HW_QUERY        = 0x6F,     /* 只读硬件状态，不切组，不清锁存 */
    CMD_DRIVER_REINIT   = 0x75,     /* 仅停机、无急停且参数为 1 时受控重初始化（绝不自启动电机） */
    CMD_TRACE_ARM       = 0x76,     /* 1 等待有感电流目标变化，0 取消 */
    CMD_TRACE_READ      = 0x77,     /* 仅通过 USB 读取 */
    /* 0xB0～BF 暂存编码器系数，0x7E/7F 控制与保存，0xC0 调齿槽，0xC1 自检。
 * 0xD0～D6 设置位置参数与目标，0x77 的 194～202 页返回扩展诊断。 */
    CMD_EMERGENCY       = VOFA_ESTOP_ID      /* 急停 */
};


/* ============================================================================
 *  三、变量组：业务上报（上位机看的状态量）
 * ==========================================================================*/
extern volatile uint8_t  VOFA_CalibResult;  /* 校准结果 0=没做 1=成功 2=失败 */
extern volatile uint8_t  VOFA_CogState;     /* 齿槽表状态 COG_ST_* */
extern volatile uint8_t  VOFA_CogBad;       /* 标定失败作废 bin 数 */
extern volatile float    VOFA_CogRaw;       /* 标定实时保持电流 Iq A */
extern volatile float    VOFA_CogAmp;       /* 补偿峰值 A */
void VOFA_DiscardPendingSample(void);
extern volatile uint8_t  VOFA_DiagReq;      /* 0x62 只读详细诊断输出请求（主循环消费） */
extern volatile uint8_t  VOFA_ReinitReq;    /* 0x75 受控重新初始化请求（主循环消费） */


/* ============================================================================
 *  四、对外接口
 * ==========================================================================*/

/* 上电初始化：注册端口回调 + 初始化两个端口 + 先发一帧空帧占位 */
void    VOFA_Init(void);

/* 电流环中断里调用：先判是否到达上报分频且缓冲空闲（非上报拍跳过 12 路组装） */
uint8_t VOFA_NeedFrame(void);

/* 电流环中断里调用：直接组装并发布一帧（配合 VOFA_NeedFrame 使用） */
void    VOFA_PushNow(const float *ch);

/* 电流环中断里调用：把这一拍的通道数据推出去（内部按 VOFA_DIV 分频） */
void    VOFA_Push(const float *ch);

/* 主循环调用：提交待发帧 + 派发下行命令 */
void    VOFA_Poll(void);

/* 运行时切换上行链路（命令 0x6D） */
void    VOFA_SetLink(uint8_t link);
uint8_t VOFA_GetLink(void);


/* ============================================================================
 *  五、兼容接口（旧名，转发到 comm_usb 的统计量）
 * ==========================================================================*/
#define VOFA_UsbTxPending()     ((uint16_t)g_usb_stat.pending)
#define VOFA_Rx_CmdCnt          (g_vofa_proto.cmd_cnt)
#define VOFA_Rx_CmdId           (g_vofa_proto.cmd_id)
#define VOFA_UsbTxBusy()        CommUsb_TxState()
#define VOFA_UsbDropCnt()       ((uint16_t)g_usb_stat.tx_drop)

#endif /* __VOFA_H_ */
