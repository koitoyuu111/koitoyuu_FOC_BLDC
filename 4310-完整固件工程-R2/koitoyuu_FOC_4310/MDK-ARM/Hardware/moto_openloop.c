/* 开环运行（V/F 开环 + I/F 强拖）

  组成：Moto_Open_Loop（V/F 状态机入口）、OpenLoop_Stage/VF/Angle（ALIGN→RAMP→RUN）、
        Moto_IF_Loop（I/F：开环角度 + q 轴电流闭环）。
  依赖：I/F 被无感环复用（切入前先 I/F 强拖）。
 */

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>











/***********************************************************
* @brief  开环状态复位
***********************************************************/
void Moto_OpenLoop_Reset(void)
{
    M0_Param.ol_stage = OL_ALIGN;
    M0_Param.ol_theta = 0.0f;
    M0_Param.ol_w     = 0.0f;
    M0_Param.ol_t     = 0.0f;
    M0_Param.Ud = 0.0f;
    M0_Param.Uq = 0.0f;

    /* 编码器由 ADC 中断连续更新，主循环不得打断 DMA 读数。 */
    M0_Param.n_cmd_rpm = 0.0f;
}


/* @brief 开环状态机：ALIGN → RAMP → RUN（每 50 µs 推一次） */
void Moto_OpenLoop_Stage(const float w_target, const float dw_step)
{
    uint8_t reached = 0u;               /* 本拍是否已爬到目标速度 */

    switch (M0_Param.ol_stage)
    {
        case OL_ALIGN:
            /* d 轴灌直流，θ 固定在 0（sin(0)=0, cos(0)=1） */
            M0_Param.ol_w     = 0.0f;
            M0_Param.ol_theta = 0.0f;
            /* 对齐电压由"对齐电流 × 相电阻"算出来 —— 改 Rs 或对齐电流都自动跟随 */
            M0_Param.Ud       = M0_Param.ol_align_i_a * M0_Param.Rs;
            M0_Param.Uq       = 0.0f;

            if (M0_Param.ol_t >= OL_Align_S)
            {
                M0_Param.ol_t     = 0.0f;
                M0_Param.ol_stage = OL_RAMP;        /* 对齐够久了，转升频 */
            }
            /* ⚠ 刻意【不】在这里标定电角度零点！
             * ALIGN 是纯 d 轴电流，对齐力矩（2.07 mN·m/rad）压不住齿槽，
             * 转子会卡在最近的齿槽位 → 零点不确定度 ±15° 电角度。
             * 真正的零点靠 Calib_ThetaAccum() 在【转起来之后】累计。
             * 原因详见 Calib.h 顶部那段。 */
            break;

        case OL_RAMP:
        case OL_RUN:
        default:
            /* 不管目标怎么变，电角速度都【按斜率】爬过去 —— 升、降都要。 */
            if (M0_Param.ol_w < w_target)
            {
                M0_Param.ol_w += dw_step;
                if (M0_Param.ol_w >= w_target)
                {
                    M0_Param.ol_w = w_target;
                    reached = 1u;
                }
            }
            else if (M0_Param.ol_w > w_target)
            {
                M0_Param.ol_w -= dw_step;
                if (M0_Param.ol_w <= w_target)
                {
                    M0_Param.ol_w = w_target;
                    reached = 1u;
                }
            }
            else
            {
                reached = 1u;                           /* 本来就在目标上 */
            }

            /* 升频阶段爬到目标了就转匀速（只是状态标记，之后行为一样）。
             * 用 reached 标志而不是 ol_w >= w_target —— 目标为负时后者会误判。 */
            if ((M0_Param.ol_stage == OL_RAMP) && (reached != 0u))
            {
                M0_Param.ol_stage = OL_RUN;
            }
            break;
    }
}


/* @brief V/F 算电压 —— RAMP / RUN 共用同一条曲线 */
void Moto_OpenLoop_VF(void)
{
    const float f_e     = M0_Param.ol_w / _2PI;         /* 带符号电频率 Hz：负 = 反转 */
    const float f_abs   = fabsf(f_e);                   /* 电压【幅值】只看大小 */
    const float sgn     = (f_e >= 0.0f) ? (1.0f) : (-1.0f);
    const float u_limit = M0_Param.DC * 0.57735f;       /* SVPWM 线性区上限 Vdc/√3 */
    float       u;

    M0_Param.Ud = 0.0f;

    /* 幅值：Uq = V_boost + Kvf·|f_e|
     * ⚠ 这里必须用绝对值！直接用带符号的 f_e 会让 boost 项在反转时算反 ——
     * 比如 f_e = −106 Hz，若写成 boost + kvf·f_e = 1.605 − 6.89 = −5.29 V，
     * 幅值就短了一大截（正确应是 −(1.605 + 6.89) = −8.5 V）。 */
    u = M0_Param.ol_boost_v + M0_Param.ol_kvf * f_abs;

    /* 过调制保护：相电压峰值不能超过 Vdc/√3（1/√3 ≈ 0.57735）。
     * 用实时母线电压 DC 算，母线掉压时也能跟着收。 */
    if (u > u_limit)
    {
        u = u_limit;
    }

    /* 方向：反转时整个 q 轴电压取负 —— 电压矢量往反方向"领"，
     * 磁场才会反着转。f_e = 0 时取正（给一点保持力矩，避免零速附近发飘）。 */
    M0_Param.Uq = sgn * u;
}


/* @brief 推进开环电角度（自己积分出来的，不读编码器 —— 这就是"开环"的含义） */
void Moto_OpenLoop_Angle(const float Ts)
{
    M0_Param.ol_theta += M0_Param.ol_w * Ts * OL_Dir;   /* OL_Dir = +1 正转 / -1 反转 */

    /* 卷绕到 [-2π, 2π]，免得长时间累加丢精度 */
    /* 卷绕改成只卷到 [0, 2π)，和 SMO 的 θ̂ 同口径。 */
    if (M0_Param.ol_theta >= _2PI) { M0_Param.ol_theta -= _2PI; }
    if (M0_Param.ol_theta <   0.0f) { M0_Param.ol_theta += _2PI; }

    M0_Param.w  = M0_Param.ol_w;
    M0_Param.wt = M0_Param.ol_theta;
}

/* @brief 开环运行任务（20 kHz 中断里调用） */
void Moto_Open_Loop(void)
{
    const float Ts       = M0_Param.Ts;                             /* 50 us */
    const float w_target = _2PI * M0_Param.ol_f_e_hz;               /* 目标电角速度 rad/s */
    const float dw_step  = _2PI * M0_Param.ol_accel_hz_s * Ts;      /* 每个中断的电角速度增量 */

    M0_Param.ol_t += Ts;

    /**** ① 状态机 ****/
    Moto_OpenLoop_Stage(w_target, dw_step);

    /**** ② V/F 算电压 ****/
    /* ALIGN 阶段由状态机直接给了 d 轴直流，这里不能覆盖掉它。 */
    if (M0_Param.ol_stage != OL_ALIGN)
    {
        Moto_OpenLoop_VF();
    }

    /**** ③ 推进电角度 ****/
    Moto_OpenLoop_Angle(Ts);

    /**** ④ 采电流 + 变换 ****/
    Moto_DSP(&M0_Param);

    /**** ⑤ 调制输出 ****/
    Moto_upDate(&M0_Param);

    Enc_Update();
    if (!Enc_IsHealthy())
    {
        /* 手动 V/F 无需编码器。自动标定丢失反馈时先停，主循环再清理。 */
        if (Calib_AutoBusy())
        {
            g_stop_reason = 8u;
            Moto_Set_State(moto_Stop);
        }
        return;
    }

    /**** ⑥b 编码器方向自检 + 电角度零点累计（转起来之后自动收敛）****/
    if (Calib_AutoBusy())
    {
        Calib_EncDirCheck();
        Calib_ThetaAccum();
    }

    /**** ⑦ 给上位机波形：已由 Moto_Handler() 末尾统一调用，此处不再重复调用 ****/
}


/* @brief I/F 强拖（，10-20 加回 ALIGN 段） */
#define IF_ACC_RPM_S     (20.0f)  /* 频率斜坡 20 rpm/s（10-20：50→20，2s 到不了 100 */
void Moto_IF_Loop(void)
{
    /* IF_Mode 也要做自动切换判断。 */
    if (Moto_SL_AutoSwitch() != 0u)
    {
        /* 关键修复：切完必须立刻 return。 */
        return;
    }

    /* 修：I/F 只负责"给目标 + 给电流"，斜坡和角度积分【只】在 */
    /*加保护 —— 只有当前真的是开环角时才写。
     * 原版是无条件写，会在 AutoSwitch 刚切到 SMO 后把它改回 OL。 */
    if (M0_Param.cur_ang_src != CUR_ANG_SMO)
    {
        M0_Param.cur_ang_src = CUR_ANG_OL;
    }

    /* 恢复 ALIGN 段 —— 这是"转子跟不上"的首要原因。 */
    if (M0_Param.ol_stage == OL_ALIGN)
    {
        /* 对齐中：什么都不给，让 ALIGN 分支干 */
    }
    else
    {
        /* 电流给定：q 轴固定、d 轴 0 → 电流环闭环（非 Speed_Mode 时用 Iq_tgt） */
        M0_Param.Id_tgt = 0.0f;
        M0_Param.Iq_tgt = (M0_Param.if_target_rpm < 0.0f) ? (-M0_Param.if_iq)
                                                          : ( M0_Param.if_iq);
        /*ch11 显示【真目标】。Moto_Enc_Update 已经不再
         * 用 ol_w 的实时换算覆盖它了（IF/SL 被排除），这里必须补上，
         * 否则 I/F 阶段 ch11 恒 0。 */
        M0_Param.n_cmd_rpm = M0_Param.if_target_rpm;
    }

    Moto_Current_Loop();
}
