/* 速度环每两次电流中断执行一次。位置环和无感闭环复用速度 PI。
 * 只有有感纯速度模式使用设定值加权，位置模式单独选择测速补偿。 */
#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/* 反馈单位为机械 RPM。编码器方向在此统一，观测器转速沿用其自身坐标。 */
static float Spd_Feedback(void)
{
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
    return n_fb;
}

/* 两自由度设定值滤波，时间常数取 Kp/Ki，旁路时同步历史量。 */
static float Spd_WeightReference(float spd_ref, float kp, float ki, float Ts_spd)
{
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
    return spd_eff;
}

/* 纯速度回零且正在反向制动时减慢反算，防止积分器积累反向电流。 */
static float Spd_Integrate(float err_rpm, float spd_ref, float n_fb,
                           float kp, float ki, float iq_max, float Ts_spd)
{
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
    return iq;
}

/* 库仑摩擦补偿默认关闭，过零区不施加固定电流。 */
static float Spd_Friction(float iq, float spd_ref)
{
    if ((SPD_FRIC_IQ > 0.0f) && (fabsf(spd_ref) > SPD_FRIC_MIN))
    {
        iq += (spd_ref > 0.0f) ? SPD_FRIC_IQ : -SPD_FRIC_IQ;
    }
    return iq;
}

/* 仅齿槽标定期间生效。匀速扫表和位置保持使用不同的最小电流。 */
static float Spd_CalibrationHold(float iq)
{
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
    return iq;
}

/* 10 kHz 速度内环。先计算 PI，再叠加补偿，最后统一限流并进入电流环。 */
void Moto_Speed_PI(float spd_ref)
{
    const float Ts_spd = M0_Param.Ts * (float)SPD_LOOP_DIV;
    const float n_fb = Spd_Feedback();
    float kp = M0_Param.spd_kp;
    float ki = M0_Param.spd_ki;
    float iq_max = M0_Param.spd_iq_max;      /* 有感：用全局设定（默认 ±1.2 A） */
    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 无感闭环同比缩放，保持穿越频率落在 PLL 带宽 1/3 内 */
        kp *= SL_SPD_GAIN_SCALE;
        ki *= SL_SPD_GAIN_SCALE;

        /* 无感下把速度环输出钳到 ±SL_SPD_IQ_MAX_A（小惯量电机，给多了会冲车） */
        if (iq_max > SL_SPD_IQ_MAX_A) { iq_max = SL_SPD_IQ_MAX_A; }
    }

    float spd_eff = Spd_WeightReference(spd_ref, kp, ki, Ts_spd);
    float iq = Spd_Integrate(spd_eff - n_fb, spd_ref, n_fb, kp, ki, iq_max, Ts_spd);
    iq = Spd_Friction(iq, spd_ref);
    iq = Spd_CalibrationHold(iq);
    if (iq >  iq_max) iq =  iq_max;
    if (iq < -iq_max) iq = -iq_max;

    M0_Param.Iq_tgt  = iq;                /* 电流环目标（内环跟随）*/
    M0_Param.spd_ref = spd_ref;
    M0_Param.n_cmd_rpm = M0_Param.spd_target_rpm;   /* 上位机显示目标转速 */

    Moto_Current_Loop();                  /* 内环：电流环（含前馈/SVPWM）*/
}

/* 每个电流拍都检查撤销条件，不能等到速度环分频结束。 */
static void Spd_CheckSweep(void)
{
    if (M0_Param.sweep_tick || M0_Param.sweep_stable) {
        if (!M0_Param.spd_en || M0_Param.Mode!=Speed_Mode || M0_Param.State!=moto_Start ||
            M0_Param.cur_ang_src!=CUR_ANG_ENC || M0_Param.spd_target_rpm!=400.0f ||
            M0_Param.vofa_grp!=VOFA_GRP_SPD || M0_Param.cog_en || M0_Param.ang_on ||
            M0_Param.cog_cal || !M0_Param.calib_ok) {
            M0_Param.sweep_tick=M0_Param.sweep_stable=0;
        }
    }
}

/* 齿槽扫表和低速角度辅助先生成角度参考，再叠加机械角误差反馈。 */
static float Spd_AngleReference(float Ts_spd)
{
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
    return spd_ref;
}

/* 14 档定频注入。每档 2 秒，激励段只取完整周期，余下时间保持基速。
 * 撤销试验只撤掉扰动，不能代替停机。 */
static float Spd_SweepReference(float spd_ref)
{
    if(M0_Param.sweep_tick){
        static const uint8_t freq[]={10,20,30,40,50,60,66,70,74,80,90,100,120,140};
        uint32_t tick=M0_Param.sweep_tick-1u, bin=tick/20000u, local=tick%20000u;
        M0_Param.sweep_stable=0;
        if(bin>=sizeof(freq) || spd_ref!=400.0f || M0_Param.ang_on ||
           !(fabsf(g_enc.rpm*M0_Param.enc_dir-400.0f)<80.0f) ||
           fabsf(M0_Param.Iq_tgt)>=.95f*M0_Param.spd_iq_max){
            M0_Param.sweep_tick=0;
        }else{
            /* 向下取整周期数，避免档间发生正弦截断跳变。 */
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
    return spd_ref;
}

void Moto_Speed_Loop(void)
{
    Spd_CheckSweep();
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

    float spd_ref = Spd_AngleReference(Ts_spd);
    Moto_Speed_PI(Spd_SweepReference(spd_ref));
}
