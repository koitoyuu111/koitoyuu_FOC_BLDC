/*============================================================================
 * 文件    Moto_Task.h    调度接口
 *
 * 函数索引
 *   Moto_StopInvalidFeedback()         反馈无效时记录原因并请求停机
 ============================================================================*/

#ifndef __MOTO_TASK_H_
#define __MOTO_TASK_H_

/**** 头文件 ****/
#include "Moto.h"


/**** 对外接口（供 vofa_cmd / Moto.c 调用）****/
/* 数值或反馈无效时复用协议中的停机原因 8。先撤销给定再走统一停止路径，
 * 由 Moto_Set_State 清积分、撤销轨迹并写零占空比，不在中断中自动重启。 */
/* 函数名  Moto_StopInvalidFeedback()    功能  反馈无效时记录原因并请求停机 */
static inline void Moto_StopInvalidFeedback(void)
{
    g_stop_reason = 8u;
    M0_Param.Id_tgt = 0.0f;
    M0_Param.Iq_tgt = 0.0f;
    M0_Param.spd_target_rpm = 0.0f;
    Moto_Set_State(moto_Stop);
}

void Moto_Handler(void);                /* 20 kHz 任务调度（ADC 中断里调） */

void Moto_Current_Offset_Calib(void);   /* 电流零点校准 */
void Moto_InvalidateCurrentOffset(void);
void Moto_Calib_Restart(void);          /* 重新做一次零点校准（会把累加器清零） */

void Moto_Open_Loop(void);              /* 开环运行（V/F） */
void Moto_OpenLoop_Reset(void);         /* 开环状态复位 */

void Moto_Current_Loop(void);           /* 电流环（力矩模式） */
void Moto_Current_Reset(void);          /* 清积分 + 清目标斜坡（进模式/停机时调） */
void Moto_Current_ClearInteg(void);     /* 只清积分（换 PI 参数时调，目标保持不动） */
void Moto_Current_SetIqRef(float iq_a); /* 顶住 Iq 斜坡内部状态（无感切入前预置） */

/* 无感切入/切出（手动 0x67 和自动切换共用同一套动作） */
uint8_t Moto_SL_Engage(void);
void    Moto_SL_Reset(void);
void    Moto_SL_OnStart(void);


/**** 模块间接口（按功能拆分后，这几个函数被兄弟模块调用，外部不要直接用）****/
void    Moto_Speed_PI(float reference_rpm);   /* moto_speed.c：位置环 / 无感环复用 */
void    Moto_Speed_Loop(void);          /* moto_speed.c */
void    Moto_Position_Reset(void);    /* 清轨迹速度和位置分频相位 */
void    Moto_Position_Loop(void);       /* moto_pos.c    */
void    Moto_IF_Loop(void);             /* moto_openloop.c：无感环切入前复用 */
void    Moto_OpenLoop_Stage(float w_target, float dw_step);  /* moto_openloop.c：电流环的 IF 分支要用 */
void    Moto_OpenLoop_Angle(float Ts);                       /* moto_openloop.c */
void    Moto_SL_Speed_Loop(void);       /* moto_sl.c     */

extern uint8_t g_spd_div;               /* 速度外环分频计数（三个外环共用） */


/**** 全局状态（定义在 Moto_Task.c）****/
/* 手动或自动切入无感时的电角度对齐量，单位 rad。 */
extern float g_sl_align_off;

/* 切入后等待编码器测速差滤波收敛的剩余拍数。 */
extern uint16_t g_sl_settle;

/* 无感速度参考（rpm）。IF_RAMP_BYPASS_SL 非零时直通，否则按斜率跟随目标。 */
extern float g_sl_spd_ref;

/* 组 5 的 CH11，当前窗口满足率（%）。禁用或非适用模式时为 −1。 */
extern float g_sl_auto_dbg;

/* 无感交接仅作用于 SMO 角度源，电流轴参考和历史量逐拍同步换基。 */
uint8_t Moto_BiasReady(void);         /* 原始编码器与观测器均可用于零偏校准 */
float Moto_SL_OpenTarget(void);       /* 反转期间场速先降至零 */
void Moto_SL_Reference(float *id_a, float *iq_a);
void Moto_Current_Rotate(float step_rad);
uint8_t Moto_SL_Stage(void);
float Moto_SL_TorqueCurrent(void);
extern float g_sl_id_ref_a;   /* 组 13 实际送入电流 PI 的 d 轴参考 */


#endif // __MOTO_TASK_H_
