/*============================================================================
 * 文件    moto_sl.c    无感速度控制与角度源切换
 * 入口    Moto_SL_Speed_Loop()
 * 切入前用 I/F 强拖，切入后以 SMO 角度和估速闭环运行。
 * 阈值和窗口由 Moto.h 中的 SL 系列常量控制。
 *
 * 函数索引
 *   Moto_SL_Speed_Loop()             执行自动切换、失锁监测和无感速度控制
 *   Moto_SL_Engage()                 检查启用条件并把角度源切到 SMO
 *   Moto_SL_Disengage()              从观测角切回开环积分角
 *   Moto_SL_AutoSwitch()             按转速、反电势和窗口满足率决定切入或退出
 ============================================================================*/

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/***********************************************************
 * 函数名  Moto_SL_Engage()
 * @brief  检查启用条件并把角度源切到 SMO
 * @return 切入成功返回 1，运行、观测器、转速或反电势条件不符时返回 0。
 * @note   用当前角建立对齐差，以受限的交接电流初始化速度积分。
 ***********************************************************/
uint8_t Moto_SL_Engage(void)
{
    /* ① 四条件：当前已使能运行、观测器在跑、转速够、反电势够
     *    （防止在 moto_Stop 失能态下误发 0x67 绕过 0x01 启动电机） */
    if ((M0_Param.State != moto_Start) ||
        (M0_Param.smo_en == 0u) ||
        (fabsf(SMO.n_rpm) <= SL_CLOSE_N_MIN) ||
        (SMO.E_mag <= SL_CLOSE_E_MIN))
    {
        return 0u;
    }

    /* 切入阈值使用速度绝对值，正反转共用判据。 */

    /* ② 先进模式。⚠ Moto_Set_Mode 会把 cur_ang_src 覆盖成 OL，
     * 所以必须在改角度源【之前】调。 */
    if (M0_Param.Mode != SL_Speed_Mode)
    {
        Moto_Current_Reset();
        Moto_Set_Mode(SL_Speed_Mode);
    }

    /* ③ 相位对齐：用【旧的 wt】算角差，让切换第一拍 th ≡ 旧 wt */
    {
        float e0 = SMO.theta_e - M0_Param.smo_zero_off - M0_Param.wt;
        e0 = foc_wrap_pi(e0);
        g_sl_align_off = e0;
    }

    /* ④ 切角度源（必须在 Set_Mode 之后） */
    M0_Param.cur_ang_src = CUR_ANG_SMO;

    /* ⑤ 当 I/F 目标幅值大于 10 rpm 时沿用该目标，否则使用观测速度。 */
    M0_Param.spd_target_rpm =
        (fabsf(M0_Param.if_target_rpm) > 10.0f)
            ? M0_Param.if_target_rpm
            : SMO.n_rpm;

    /* ⑥ 以限幅后的估计转速初始化参考。 */
    {
        float n0 = SMO.n_rpm;
        if (!(n0 == n0))   { n0 = 0.0f; }             /* NaN */
        if (n0 >  1000.0f) { n0 =  1000.0f; }
        if (n0 < -1000.0f) { n0 = -1000.0f; }
        g_sl_spd_ref = n0;
    }

    /* ⑦ 将实测 Iq 限制在 ±SL_IQ_HOLD_MAX_A 内，用于初始化速度积分和 Iq 目标。 */
    {
        float iq_hold = M0_Param.Iq;
        if (iq_hold >  SL_IQ_HOLD_MAX_A) { iq_hold =  SL_IQ_HOLD_MAX_A; }
        if (iq_hold < -SL_IQ_HOLD_MAX_A) { iq_hold = -SL_IQ_HOLD_MAX_A; }
        M0_Param.spd_integ = iq_hold;
        M0_Param.Iq_tgt    = iq_hold;
    }

    /* ⑧ 静默期 + 启动 */
    g_sl_settle      = 4000u;
    Moto_Set_State(moto_Start);
    VOFA_CalibResult = 30u;             /* 30 = 无感闭环已切入 */
    return 1u;
}

/***********************************************************
 * 函数名  Moto_SL_Disengage()
 * @brief  从观测角切回开环积分角
 * 输出    用观测角和速度初始化开环状态，清除无感给定和积分。
 * @note   与失锁保护分支不同，此处尝试保留 I/F 目标。
 ***********************************************************/
void Moto_SL_Disengage(void)
{
    if (fabsf(M0_Param.if_target_rpm) < 10.0f)
    {
        float n = SMO.n_rpm;
        if (!(n == n))            { n = 0.0f; }        /* NaN */
        if (n >  1000.0f)         { n =  1000.0f; }
        if (n < -1000.0f)         { n = -1000.0f; }
        M0_Param.if_target_rpm = n;
    }

    /* 将观测角和速度交还开环，避免从静止对齐重新开始。 */
    {
        float th = SMO.theta_e - M0_Param.smo_zero_off - g_sl_align_off;
        float n  = SMO.n_rpm;

        if (!(th == th)) { th = 0.0f; }                 /* NaN */
        th = foc_wrap_2pi(th);
        M0_Param.ol_theta = th;

        if (!(n == n))    { n = 0.0f; }
        if (n >  1000.0f) { n =  1000.0f; }
        if (n < -1000.0f) { n = -1000.0f; }
        M0_Param.ol_w = n * (_2PI * M0_Param.Pole / 60.0f);

        M0_Param.ol_stage = OL_RUN;                     /* 跳过 ALIGN */
    }

    M0_Param.cur_ang_src    = CUR_ANG_OL;
    M0_Param.spd_target_rpm = 0.0f;     /* 速度环目标清零，等下次切入再设 */
    M0_Param.spd_integ      = 0.0f;

    g_sl_align_off = 0.0f;
    g_sl_settle    = 0u;
    g_sl_spd_ref   = 0.0f;

    VOFA_CalibResult = 39u;             /* 39 = 自动切回 I/F（36 已被"失锁退回"占用：32+4）*/
}


/* 自动切换判断：20 kHz 每拍调，带滞环和确认拍数 */
/* 组 5 的 CH11 为当前窗口满足率（0～100%），禁用或模式不匹配时为 −1。 */
float g_sl_auto_dbg = 0.0f;

/***********************************************************
 * 函数名  Moto_SL_AutoSwitch()
 * @brief  按转速、反电势和窗口满足率决定切入或退出
 * @return 本次完成切换返回 1，否则返回 0。
 * @note   升速与降速使用不同的阈值和窗口，g_sl_auto_dbg 输出判定进度。
 ***********************************************************/
uint8_t Moto_SL_AutoSwitch(void)
{
    /* 分别统计窗口总拍数和满足条件的拍数，每个窗口结束后清零。 */
    static uint16_t s_win_tot = 0u;     /* 当前窗口已统计的拍数 */
    static uint16_t s_win_ok  = 0u;     /* 其中判据满足的拍数   */

    if ((M0_Param.sl_auto_en == 0u) ||
        ((M0_Param.Mode != SL_Speed_Mode) && (M0_Param.Mode != IF_Mode)))
    {
        s_win_tot = 0u;
        s_win_ok  = 0u;
        g_sl_auto_dbg = -1.0f;
        return 0u;
    }

    const float n_abs = fabsf(SMO.n_rpm);

    if (M0_Param.cur_ang_src == CUR_ANG_OL)
    {
        /* 升速窗口同时检查转速幅值和反电势幅值，按 SL_AUTO_UP_PCT 判定。 */
        s_win_tot++;
        if ((n_abs >= SL_AUTO_UP_RPM) && (SMO.E_mag >= SL_AUTO_UP_E))
        {
            s_win_ok++;
        }

        /* 当前窗口中满足条件的拍数占比。 */
        g_sl_auto_dbg = (s_win_tot > 0u)
                            ? (100.0f * (float)s_win_ok / (float)s_win_tot)
                            : 0.0f;

        if (s_win_tot >= SL_AUTO_UP_N)
        {
            uint8_t engaged = 0u;
            if (s_win_ok >= (uint16_t)((uint32_t)SL_AUTO_UP_N * SL_AUTO_UP_PCT / 100u))
            {
                engaged = Moto_SL_Engage();
            }
            s_win_tot = 0u;
            s_win_ok  = 0u;
            return engaged;
        }
    }
    else if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 降速窗口按低速样本占比决定是否交还 I/F。 */
        s_win_tot++;
        if (n_abs <= SL_AUTO_DN_RPM)
        {
            s_win_ok++;
        }

        g_sl_auto_dbg = (s_win_tot > 0u)
                            ? (100.0f * (float)s_win_ok / (float)s_win_tot)
                            : 0.0f;

        if (s_win_tot >= SL_AUTO_DN_N)
        {
            uint8_t dis = 0u;
            if (s_win_ok >= (uint16_t)((uint32_t)SL_AUTO_DN_N * SL_AUTO_DN_PCT / 100u))
            {
                Moto_SL_Disengage();
                dis = 1u;
            }
            s_win_tot = 0u;
            s_win_ok  = 0u;
            return dis;
        }
    }
    return 0u;
}

/***********************************************************
 * 函数名  Moto_SL_Speed_Loop()
 * @brief  执行自动切换、失锁监测和无感速度控制
 * 输出    未进入 SMO 时走 I/F，进入后按分频调用速度 PI。
 * @note   失锁持续达到 SL_LOST_N 时撤销速度目标并返回开环角路径。
 ***********************************************************/
void Moto_SL_Speed_Loop(void)
{
    Moto_SL_AutoSwitch();

    /*分两段，由角度源决定走哪段：
     * cur_ang_src == CUR_ANG_OL  → 第一阶段：I/F 强拖（Iq 固定、角度开环）
     * cur_ang_src == CUR_ANG_SMO → 第二阶段：观测角闭环（速度 PI + 电流环）
     * 0x67 负责从前者切到后者；下面检测到失锁会自动退回前者。 */
    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        static uint16_t s_lost_cnt = 0u;
        static float    s_dn_f     = 0.0f;   /* 转速差的低通值 */
        uint8_t lost = 0u;
        uint8_t why  = 0u;                   /* 失锁原因位掩码，可同时置位。 */

        /* 每拍汇总失锁条件，任一条件持续成立时累计计数。 */
        if (SMO.E_mag < SL_LOST_E_V) { why |= 1u; }

        /* 频繁重捕获也视为失锁迹象。 */
        if (SMO.reacq_cnt >= SL_LOST_REACQ) { why |= 4u; }

        /* 仅编译时打开 SL_ENC_XCHECK_EN 且编码器可用时，检查滤波转速差。 */
        if ((SL_ENC_XCHECK_EN != 0) && (g_enc.en != 0u))
        {
            float dn = SMO.n_rpm - (g_enc.rpm * M0_Param.enc_dir);
            s_dn_f += SL_DN_LPF_K * (dn - s_dn_f);
            if (fabsf(s_dn_f) > SL_LOST_DN_RPM) { why |= 2u; }
        }
        else
        {
            s_dn_f = 0.0f;
        }

        lost = (why != 0u) ? 1u : 0u;

        /* 静默期暂缓失锁判定，让速度反馈换源后的瞬态衰减。 */
        if (g_sl_settle > 0u)
        {
            g_sl_settle--;
            s_lost_cnt = 0u;
            lost = 0u;
        }

        if (lost)
        {
            if (s_lost_cnt < 0xFFFFu) { s_lost_cnt++; }
            if (s_lost_cnt >= SL_LOST_N)
            {
                /* 退回开环角。⚠ 不调 Moto_OpenLoop_Reset()：那会重新走 ALIGN */
                s_lost_cnt              = 0u;
                s_dn_f                  = 0.0f;
                g_sl_settle             = 0u;
                g_sl_align_off          = 0.0f;     /* 退回就别留着对齐量了 */
                M0_Param.cur_ang_src    = CUR_ANG_OL;
                M0_Param.if_target_rpm  = 0.0f;
                M0_Param.spd_target_rpm = 0.0f;
                M0_Param.spd_integ      = 0.0f;
                M0_Param.Iq_tgt         = 0.0f;
                /* 结果码为 32 加原因位掩码。位 0 表示反电势低，位 1 表示转速差超限，位 2 表示重捕获次数超限。 */
                VOFA_CalibResult        = 32u + (uint16_t)why;
                Moto_IF_Loop();
                return;
            }
        }
        else
        {
            s_lost_cnt = 0u;
        }

        /* 按速度环分频执行 PI，使积分周期与 Ts_spd 一致。 */
        if (++g_spd_div < SPD_LOOP_DIV)
        {
            Moto_Current_Loop();
            return;
        }
        g_spd_div = 0u;

        /* IF_RAMP_BYPASS_SL 非零时直通目标，否则每拍最多变化 SL_SPD_SLEW_RPM_S × Ts_spd。 */
#if (IF_RAMP_BYPASS_SL != 0u)
        g_sl_spd_ref = M0_Param.spd_target_rpm;
#else
        {
            const float Ts_spd = M0_Param.Ts * (float)SPD_LOOP_DIV;   /* 100 µs */
            const float step   = SL_SPD_SLEW_RPM_S * Ts_spd;

            if (g_sl_spd_ref < M0_Param.spd_target_rpm)
            {
                g_sl_spd_ref += step;
                if (g_sl_spd_ref > M0_Param.spd_target_rpm) { g_sl_spd_ref = M0_Param.spd_target_rpm; }
            }
            else if (g_sl_spd_ref > M0_Param.spd_target_rpm)
            {
                g_sl_spd_ref -= step;
                if (g_sl_spd_ref < M0_Param.spd_target_rpm) { g_sl_spd_ref = M0_Param.spd_target_rpm; }
            }
        }
#endif

        Moto_Speed_PI(g_sl_spd_ref);
    }
    else
    {
        Moto_IF_Loop();      /* 第一阶段：与 I/F 强拖完全一致 */
    }
}
