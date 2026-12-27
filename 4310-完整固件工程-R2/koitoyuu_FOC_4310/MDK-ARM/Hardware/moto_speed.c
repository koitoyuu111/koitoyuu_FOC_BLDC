/* 速度环

  组成：Moto_Speed_PI（PI 内核 + 低速增益提升 + 摩擦前馈）、Moto_Speed_Loop（分频 + 调用电流环）。
  依赖：Moto_Speed_PI 同时被位置环和无感速度环复用，所以不能 static。
 */

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>



/* @brief 速度 PI 内核（从 Moto_Speed_Loop 抽出） */
void Moto_Speed_PI(float spd_ref)
{
    const float Ts_spd = M0_Param.Ts * (float)SPD_LOOP_DIV;   /* 外环周期 100µs (10 kHz) */

    /* 测速源跟着角度源走 —— 有感侧乘 enc_dir 与电角度正方向对齐，防止 enc_dir=-1 时正反馈 */
    float n_fb = (M0_Param.cur_ang_src == CUR_ANG_SMO)
                           ? SMO.n_rpm
                           : (g_enc.rpm * M0_Param.enc_dir);

    if (g_enc.fit_on && g_enc.fit_ready && g_enc.fit_dir == M0_Param.enc_dir &&
        M0_Param.Mode == Speed_Mode && M0_Param.cur_ang_src == CUR_ANG_ENC &&
        !M0_Param.cog_cal && !M0_Param.ang_on && M0_Param.calib_ok) {
        n_fb -= g_enc.fit_delta;
    }
    if (M0_Param.Mode==Position_Mode && (M0_Param.servo.fit & 1u) &&
        g_enc.fit_ready && g_enc.fit_dir==M0_Param.enc_dir) n_fb -= g_enc.fit_delta;
    float kp = M0_Param.spd_kp;
    float ki = M0_Param.spd_ki;
    float iq_max = M0_Param.spd_iq_max;      /* 有感：用全局设定（默认 ±1.2 A） */

    /* 全速域统一使用基础 Kp/Ki（不再做低速倍数放大，避免低速段增益跳变与振荡） */

    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 无感闭环同比缩放，保持穿越频率落在 PLL 带宽 1/3 内 */
        kp *= SL_SPD_GAIN_SCALE;
        ki *= SL_SPD_GAIN_SCALE;

        /* 无感下把速度环输出钳到 ±SL_SPD_IQ_MAX_A（小惯量电机，给多了会冲车） */
        if (iq_max > SL_SPD_IQ_MAX_A) { iq_max = SL_SPD_IQ_MAX_A; }
    }

    /* 2-DOF PI 设定值前馈滤波：F(s) = (β·Ti·s + 1) / (Ti·s + 1)，Ti = Kp / Ki。
     * 等价于比例项设定值加权 β，同时积分器稳态无偏置、不占 iq_max 饱和空间；
     * 仅在有感纯速度模式生效，位置/无感/齿槽标定保持直通。 */
    float spd_eff = spd_ref;
    if ((M0_Param.Mode == Speed_Mode) && (M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        (M0_Param.cog_cal == 0u) && (M0_Param.ang_on == 0u))
    {
        float beta = _myClamp(M0_Param.spd_beta, 0.0f, 1.0f);
        if ((beta < 0.999f) && (ki > 1.0e-4f) && (kp > 1.0e-6f))
        {
            float ti    = kp / ki;
            float alpha = Ts_spd / (ti + Ts_spd);
            M0_Param.spd_ref_f += alpha * (spd_ref - M0_Param.spd_ref_f);
            spd_eff = beta * spd_ref + (1.0f - beta) * M0_Param.spd_ref_f;
        }
        else
        {
            M0_Param.spd_ref_f = spd_ref;
        }
    }
    else
    {
        M0_Param.spd_ref_f = spd_ref;
    }

    float err_rpm = spd_eff - n_fb;

    /* 速度阶跃至零时，过快反算会在几拍内积累与制动方向相反的电流。
     * 仅放慢有感纯速度回零时的饱和反算。积分、输出限幅及其他模式保持原值。 */
    float iq_unsat = kp * err_rpm + M0_Param.spd_integ;
    float iq_sat   = _myClamp(iq_unsat, -iq_max, iq_max);
    float aw = 0.25f;
    if ((iq_sat != iq_unsat) && (spd_ref == 0.0f) &&
        (M0_Param.Mode == Speed_Mode) && (M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        (M0_Param.cog_cal == 0u) && (M0_Param.ang_on == 0u) &&
        (iq_sat * n_fb < 0.0f))
    {
        aw = SPD_ZERO_BRAKE_AW;
    }
    M0_Param.spd_integ += ki * Ts_spd * err_rpm + aw * (iq_sat - iq_unsat);
    if (!(M0_Param.spd_integ == M0_Param.spd_integ)) { M0_Param.spd_integ = 0.0f; }
    if (M0_Param.spd_integ >  iq_max) { M0_Param.spd_integ =  iq_max; }
    if (M0_Param.spd_integ < -iq_max) { M0_Param.spd_integ = -iq_max; }

    float iq = kp * err_rpm + M0_Param.spd_integ;
    if (!(iq == iq)) { iq = 0.0f; }          /* NaN 保护 */

    /*库仑摩擦前馈（默认 0，见 Moto.h）。只在"有明确运动意图"
     * （|目标| > SPD_FRIC_MIN）时按方向加常量，静止时绝不加，防自己爬走。 */
    if ((SPD_FRIC_IQ > 0.0f) && (fabsf(spd_ref) > SPD_FRIC_MIN))
    {
        iq += (spd_ref > 0.0f) ? SPD_FRIC_IQ : -SPD_FRIC_IQ;
    }

    /* 齿槽标定期间的「保持电流垫底」 */
    if ((M0_Param.cog_cal != 0u) && (M0_Param.cog_hold_iq > 0.0f))
    {
        /* ⚠ 必须是【随误差衰减】的，不能用固定值 */
        float hold;

        if (M0_Param.cog_spin != 0u)
        {
            /* 【匀速转模式】垫底必须是固定值！ */
            hold = M0_Param.cog_hold_iq;
            if (M0_Param.spd_ref > 0.0f)
            {
                if (iq < hold) { iq = hold; }
            }
            else if (M0_Param.spd_ref < 0.0f)
            {
                if (iq > -hold) { iq = -hold; }
            }
        }
        else
        {
            /* 位置保持模式：随误差衰减（太近时会让开，避免正负来回撞） */
            float ratio = fabsf(M0_Param.ang_err) * (1.0f / 0.008f);

            if (ratio > 1.0f) { ratio = 1.0f; }
            hold = M0_Param.cog_hold_iq * ratio;

            if (M0_Param.ang_err > 0.0f)
            {
                if (iq < hold) { iq = hold; }
            }
            else if (M0_Param.ang_err < 0.0f)
            {
                if (iq > -hold) { iq = -hold; }
            }
        }
    }
    if (iq >  iq_max) iq =  iq_max;
    if (iq < -iq_max) iq = -iq_max;

    M0_Param.Iq_tgt  = iq;                /* 电流环目标（内环跟随）*/
    M0_Param.spd_ref = spd_ref;
    M0_Param.n_cmd_rpm = M0_Param.spd_target_rpm;   /* 上位机显示目标转速 */

    Moto_Current_Loop();                  /* 内环：电流环（含前馈/SVPWM）*/
}


/* @brief 速度环（Speed_Mode 专用，架构重构） */
void Moto_Speed_Loop(void)
{
    if (M0_Param.sweep_tick || M0_Param.sweep_stable) {
        if (!M0_Param.spd_en || M0_Param.Mode!=Speed_Mode || M0_Param.State!=moto_Start ||
            M0_Param.cur_ang_src!=CUR_ANG_ENC || M0_Param.spd_target_rpm!=400.0f ||
            M0_Param.vofa_grp!=VOFA_GRP_SPD || M0_Param.cog_en || M0_Param.ang_on ||
            M0_Param.cog_cal || !M0_Param.calib_ok) {
            M0_Param.sweep_tick=M0_Param.sweep_stable=0;
        }
    }
    /* 外环降频：速度环/角度环跑 10 kHz，电流环仍然每拍 20 kHz */
    if (++g_spd_div < SPD_LOOP_DIV)
    {
        Moto_Current_Loop();              /* 还没到外环节拍：只跑内环 */
        return;
    }
    g_spd_div = 0u;

    const float Ts_spd = M0_Param.Ts * (float)SPD_LOOP_DIV;   /* 外环周期 100µs */

    /* 力矩子模式（命令 0x32）：速度 PI 不参与，Iq 目标直接由 0x21 给 ---- */
    if (M0_Param.spd_en == 0u)
    {
        Moto_Current_Loop();
        return;
    }

    const float a_meas = Enc_MechRadDir(M0_Param.enc_dir);
    float spd_ref = M0_Param.spd_target_rpm;
    float ang_e   = 0.0f;
    float at_abs  = M0_Param.spd_target_rpm;
    if (at_abs < 0.0f) { at_abs = -at_abs; }

    if ((M0_Param.cog_cal != 0u) && (M0_Param.cog_spin != 0u))
    {
        /* ---- 齿槽标定·【有感闭环位置斜坡跟踪】----
         * 速度前馈 + 角度误差 P：让转子以严格恒定角速度扫过所有齿槽，
         * 既避免极低速下静摩擦卡滞/粘滑，又使全部齿槽力矩如实反映在 Iq_tgt 中。 */
        M0_Param.ang_tgt += (M0_Param.spd_target_rpm / 60.0f) * _2PI * Ts_spd;
        M0_Param.ang_tgt  = foc_wrap_2pi(M0_Param.ang_tgt);

        ang_e = M0_Param.ang_tgt - a_meas;
        ang_e = foc_wrap_pi(ang_e);

        spd_ref = M0_Param.spd_target_rpm + M0_Param.ang_kp * ang_e;
        if (spd_ref >  M0_Param.ang_spd_max) { spd_ref =  M0_Param.ang_spd_max; }
        if (spd_ref < -M0_Param.ang_spd_max) { spd_ref = -M0_Param.ang_spd_max; }

        M0_Param.ang_on = 1u;
    }
    else if (M0_Param.cog_cal != 0u)
    {
        /* 齿槽标定·位置保持：把转子钉在 ang_tgt 上（纯 P）---- */
        ang_e = M0_Param.ang_tgt - a_meas;
        ang_e = foc_wrap_pi(ang_e);

        /* 标定期间用【专用小限速】COG_HOLD_SPD_MAX（6 rpm）。 */
        {
            const float smax = (M0_Param.cog_cal != 0u) ? COG_HOLD_SPD_MAX
                                                        : M0_Param.ang_spd_max;
            spd_ref = M0_Param.ang_kp * ang_e;
            if (spd_ref >  smax) { spd_ref =  smax; }
            if (spd_ref < -smax) { spd_ref = -smax; }
        }

        M0_Param.ang_on = 1u;
    }
    else if ((M0_Param.ang_en != 0u) && (at_abs < M0_Param.ang_rpm_th) && (at_abs > ANG_LO_RPM))
    {
        /* 低速角度环：目标角按目标转速爬 + 绝对角误差 P ---- */
        M0_Param.ang_tgt += (M0_Param.spd_target_rpm / 60.0f) * _2PI * Ts_spd;
        M0_Param.ang_tgt = foc_wrap_2pi(M0_Param.ang_tgt);

        ang_e = M0_Param.ang_tgt - a_meas;
        ang_e = foc_wrap_pi(ang_e);

        spd_ref = M0_Param.spd_target_rpm + M0_Param.ang_kp * ang_e;
        if (spd_ref >  M0_Param.ang_spd_max) { spd_ref =  M0_Param.ang_spd_max; }
        if (spd_ref < -M0_Param.ang_spd_max) { spd_ref = -M0_Param.ang_spd_max; }

        M0_Param.ang_on = 1u;
    }
    else
    {
        /* 非角度环区：目标角跟随实测角（切入无冲击）*/
        M0_Param.ang_tgt = a_meas;
        M0_Param.ang_on  = 0u;
    }

    M0_Param.ang_err = ang_e;
    /* 10 kHz reference injection: 1.8 s tone, 0.2 s quiet. 14 bins, always finite. */
    if(M0_Param.sweep_tick){
        static const uint8_t freq[]={10,20,30,40,50,60,66,70,74,80,90,100,120,140};
        uint32_t tick=M0_Param.sweep_tick-1u, bin=tick/20000u, local=tick%20000u;
        M0_Param.sweep_stable=0;
        if(bin>=sizeof(freq) || spd_ref!=400.0f || M0_Param.ang_on ||
           !(fabsf(g_enc.rpm*M0_Param.enc_dir-400.0f)<80.0f) ||
           fabsf(M0_Param.Iq_tgt)>=.95f*M0_Param.spd_iq_max){
            M0_Param.sweep_tick=0;
        }else{
            /* End every tone at zero. At 66/74 Hz use a whole 1.75+ s of periods. */
            uint32_t phase=local*freq[bin];
            uint32_t cycles=(18000u*freq[bin])/10000u;
            if(phase<cycles*10000u)
                spd_ref+=20.0f*sinf((float)(phase%10000u)*(_2PI/10000.0f));
            M0_Param.sweep_tick=(tick+1u>=sizeof(freq)*20000u)?0u:tick+2u;
        }
    }else if(M0_Param.State==moto_Start && M0_Param.Mode==Speed_Mode &&
             M0_Param.cur_ang_src==CUR_ANG_ENC && M0_Param.spd_target_rpm==400.0f &&
             M0_Param.vofa_grp==VOFA_GRP_SPD && !M0_Param.cog_en && !M0_Param.cog_cal &&
             !M0_Param.ang_on && M0_Param.calib_ok && fabsf(g_enc.rpm*M0_Param.enc_dir-400)<30.0f){
        if(M0_Param.sweep_stable<5000u)++M0_Param.sweep_stable;
    }else M0_Param.sweep_stable=0;
    Moto_Speed_PI(spd_ref);
}
