/* 无感速度环（I/F → SMO 闭环）

  组成：Moto_SL_Engage（切入）、Moto_SL_Disengage（退出）、Moto_SL_AutoSwitch（高速自动切/低速自动退）、
        Moto_SL_Speed_Loop（无感速度环主体）。
  依赖：切入前跑 I/F，切入后角度来自 SMO，速度环复用 Moto_Speed_PI。
 */

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>


/*==============================================================================
 *
 * 把手动 0x67 那套动作抽成函数，让「手动切」和「自动切」走完全相同的代码 ——
 * 否则很容易出现"手动能切、自动切却炸"这种分叉，而且两份代码要同步维护。
 *============================================================================*/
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

    /*反转也能切了 —— 前提是 SMO.c 里加了 dir 方向符号
     * （PLL 环路增益在反转时不再是负的）。
     * 如果以后又出现反转切换发散，先查 SMO.dir 是否跟着 E 的旋转方向变。 */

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

    /* ⑤ 目标转速接管：优先用 I/F 设的目标，没设过就用当前观测转速 */
    M0_Param.spd_target_rpm =
        (fabsf(M0_Param.if_target_rpm) > 10.0f)
            ? M0_Param.if_target_rpm
            : SMO.n_rpm;

    /* ⑥ 斜坡初值对齐当前转速（否则从 0 开始爬，会先掉速） */
    {
        float n0 = SMO.n_rpm;
        if (!(n0 == n0))   { n0 = 0.0f; }             /* NaN */
        if (n0 >  1000.0f) { n0 =  1000.0f; }
        if (n0 < -1000.0f) { n0 = -1000.0f; }
        g_sl_spd_ref = n0;
    }

    /* ⑦ 电流连续性：把当前 Iq 灌进积分器，限幅 0.15
     *22:30 已回滚：不再调 Moto_Current_SetIqRef（配合直通一起撤） */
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


void Moto_SL_Disengage(void)
{
    /* 关键修复：不要再无条件用 n_real 接管目标。 */
    if (fabsf(M0_Param.if_target_rpm) < 10.0f)
    {
        float n = SMO.n_rpm;
        if (!(n == n))            { n = 0.0f; }        /* NaN */
        if (n >  1000.0f)         { n =  1000.0f; }
        if (n < -1000.0f)         { n = -1000.0f; }
        M0_Param.if_target_rpm = n;
    }

    /* 切出也要做【角度 + 转速】连续，否则一定抖。 */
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
/*自动切换的调试值（ch11 显示），用来让"为什么不切"自证：
 * −1        = 没使能（sl_auto_en=0）或者 Mode 不是 SL/IF
 * 0        = 使能了、模式对，但判据不满足（|n̂| < 200 或 E_mag < 2.0）
 * 1~3999     = 判据已满足，正在计确认拍数（到 4000 就切）
 * 切成功后会变成 CalibResult=30（ch8） */
float g_sl_auto_dbg = 0.0f;

/* 自动切换判断：20 kHz 每拍调，带滞环和确认拍数
 * 返回值：1 = 刚完成一次切换（切进 SMO 或退回 I/F），调用方应立刻 return，
 * 不要再执行本拍原来的动作 —— 否则会拿旧角度源算一拍电流。 */
uint8_t Moto_SL_AutoSwitch(void)
{
    /*第二版：从「连续满足」改成「窗口内满足率」。
     * 原因见 Moto.h 的 SL_AUTO_UP_PCT 说明 —— n̂ 的脉动会让连续计数
     * 永远攒不满（实测最长连续 180 拍 vs 需要 4000 拍）。 */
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
        /* 升速：窗口 200 ms，满足率 ≥ 65% 就切 ---- */
        s_win_tot++;
        if ((n_abs >= SL_AUTO_UP_RPM) && (SMO.E_mag >= SL_AUTO_UP_E))
        {
            s_win_ok++;
        }

        /* ch11 显示当前窗口的满足率（%），能切时会看到它爬到 65 以上 */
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
        /* 降速：窗口 100 ms，满足率 ≥ 60% 就退 ---- */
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


/* @brief 无感速度环（两阶段，建，10-30 补第二阶段） */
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
        uint8_t why  = 0u;                   /* 1=E 太小 2=转速差 3=两者都有 */

        /* --- 失锁检测（每拍 20 kHz 都做，才追得上一拍就飞掉的情况）---
         * ⚠ 这里【不能】用「θ̂ − wt」判失锁：切到 SMO 之后 wt 本身就是
         * SMO.theta_e 算出来的，两者恒等 → 那个判据永远显示"锁定"。
         * 必须用与角度无关的量。 */
        if (SMO.E_mag < SL_LOST_E_V) { why |= 1u; }

        /* 加相位跑飞判据。 */
        /*用【重捕获次数】判失锁。
         * 那条判据永远不成立（我写废的一条）。
         * reacq_cnt >= 3 = 30 ms 内连续重捕获 3 次 → 确实锁不住。 */
        if (SMO.reacq_cnt >= SL_LOST_REACQ) { why |= 4u; }

        /* 编码器交叉校验 —— 默认关闭（真无感里没有编码器，且它的野值会污染判据）。
         * 需要做 A/B 对照时发 0x31 ... 不行，用 g_sl_xcheck = 1 打开。 */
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

        /* ---- 静默期：切换后 200 ms 内不判失锁 ----
         * 这段时间是收敛过程（电流环从角度突变恢复 + 速度反馈换源），
         * 但 100 ms 后 n̂ 已经贴住目标 —— 提前判失锁等于把会自愈的过程掐死。
         * ⚠ 只屏蔽"判据"，电流环限幅 ±0.8 A 始终在，飞不出去。 */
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
                /*原因码（别猜，看ch8）：
                 * 33 = E_mag 太小（反电势真没了）
                 * 34 = 滤波后 |n̂ − n_real| > 100 rpm（观测跑飞）
                 * 35 = 两条同时成立 */
                VOFA_CalibResult        = 32u + (uint16_t)why;
                Moto_IF_Loop();
                return;
            }
        }
        else
        {
            s_lost_cnt = 0u;
        }

        /* --- 外环降频：和 Moto_Speed_Loop 一样 10 kHz ---
         * ⚠ 必须分频！Moto_Speed_PI 的积分项用的是 Ts_spd = Ts×SPD_LOOP_DIV，
         * 挂在 20 kHz 上直调 = 积分快 2 倍（踩过一次）。 */
        if (++g_spd_div < SPD_LOOP_DIV)
        {
            Moto_Current_Loop();
            return;
        }
        g_spd_div = 0u;

        /* ---目标转速 ---
         * 0x64 改的是 spd_target_rpm（终值）。
         * IF_RAMP_BYPASS = 0：按 SL_SPD_SLEW_RPM_S(200 rpm/s) 爬（默认，防冲车）
         * IF_RAMP_BYPASS = 1：直接赋值 = 阶跃（J 小会冲一下，用户要求） */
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
