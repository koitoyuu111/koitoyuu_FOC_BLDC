/* 默认电流中断 20 kHz，速度 PI 每两拍执行一次。调用关系如下。
 * 有感速度：目标 → 低速辅助或标定 → 扫频扰动 → 共享速度 PI → 电流环。
 * 位置和无感复用 Moto_Speed_PI，不重复经过低速辅助与扫频。
 * 用户目标 spd_target_rpm、外环给定 spd_ref 和加权给定 weighted_rpm 含义不同。
 * 局部量后缀 _rpm 为机械转速，_rad 为机械角，_a 为 q 轴电流，_s 为秒。 */
#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/* 反馈单位为机械 RPM。编码器方向在此统一，观测器转速沿用其自身坐标。 */
static float Spd_Feedback(void)
{
    float feedback_rpm = (M0_Param.cur_ang_src == CUR_ANG_SMO)
                           ? SMO.n_rpm
                           : (g_enc.rpm * M0_Param.enc_dir);

    if (g_enc.fit_on && g_enc.fit_ready && g_enc.fit_dir == M0_Param.enc_dir &&
        M0_Param.Mode == Speed_Mode && M0_Param.cur_ang_src == CUR_ANG_ENC &&
        !M0_Param.cog_cal && !M0_Param.ang_on && M0_Param.calib_ok) {
        feedback_rpm -= g_enc.fit_delta;
    }
    if (M0_Param.Mode == Position_Mode && (M0_Param.servo.fit & POS_FIT_SPEED) &&
        g_enc.fit_ready && g_enc.fit_dir==M0_Param.enc_dir) feedback_rpm -= g_enc.fit_delta;
    return feedback_rpm;
}

/* 比例设定权重 β。时间常数 Kp/Ki 的一阶滤波器与原给定按权重混合。
 * β=1 直接跟随。积分增益近零或旁路时同步状态，以免恢复时沿用旧转速。
 * 本函数不滤反馈，不改变负载扰动反馈通路。 */
static float Spd_WeightReference(float reference_rpm, float kp_a_per_rpm, float ki_a_per_rpm_s, float dt_s)
{
    float weighted_rpm = reference_rpm;
    if ((M0_Param.Mode == Speed_Mode) && (M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        (M0_Param.cog_cal == 0u) && (M0_Param.ang_on == 0u))
    {
        float beta = _myClamp(M0_Param.spd_beta, 0.0f, 1.0f);
        if ((beta < 0.999f) && (ki_a_per_rpm_s > 1.0e-4f) && (kp_a_per_rpm > 1.0e-6f))
        {
            float integral_time_s    = kp_a_per_rpm / ki_a_per_rpm_s;
            float alpha = dt_s / (integral_time_s + dt_s);
            M0_Param.spd_ref_f += alpha * (reference_rpm - M0_Param.spd_ref_f);
            weighted_rpm = beta * reference_rpm + (1.0f - beta) * M0_Param.spd_ref_f;
        }
        else
        {
            M0_Param.spd_ref_f = reference_rpm;
        }
    }
    else
    {
        M0_Param.spd_ref_f = reference_rpm;
    }
    return weighted_rpm;
}

/* 先用旧积分估计饱和差，再把 Ki·周期·误差与反算修正加到积分中。
 * 反算系数为每拍比例，无需再乘周期。仅纯速度回零且反向制动饱和时减弱反算。
 * 返回的是更新积分后的 PI 输出，摩擦与标定补偿叠加后还会做最终限流。 */
static float Spd_Integrate(float err_rpm, float reference_rpm, float feedback_rpm,
                           float kp_a_per_rpm, float ki_a_per_rpm_s, float iq_limit_a, float dt_s)
{
    float unlimited_a = kp_a_per_rpm * err_rpm + M0_Param.spd_integ;
    float limited_a   = _myClamp(unlimited_a, -iq_limit_a, iq_limit_a);
    float back_calc_gain = 0.25f;
    if ((limited_a != unlimited_a) && (reference_rpm == 0.0f) &&
        (M0_Param.Mode == Speed_Mode) && (M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        (M0_Param.cog_cal == 0u) && (M0_Param.ang_on == 0u) &&
        (limited_a * feedback_rpm < 0.0f))
    {
        back_calc_gain = SPD_ZERO_BRAKE_AW;
    }
    M0_Param.spd_integ += ki_a_per_rpm_s * dt_s * err_rpm + back_calc_gain * (limited_a - unlimited_a);
    if (!isfinite(M0_Param.spd_integ)) return M0_Param.spd_integ;
    if (M0_Param.spd_integ >  iq_limit_a) { M0_Param.spd_integ =  iq_limit_a; }
    if (M0_Param.spd_integ < -iq_limit_a) { M0_Param.spd_integ = -iq_limit_a; }

    return kp_a_per_rpm * err_rpm + M0_Param.spd_integ;
}

/* 库仑摩擦补偿默认关闭，过零区不施加固定电流。 */
static float Spd_Friction(float iq_a, float reference_rpm)
{
    if ((SPD_FRIC_IQ > 0.0f) && (fabsf(reference_rpm) > SPD_FRIC_MIN))
    {
        iq_a += (reference_rpm > 0.0f) ? SPD_FRIC_IQ : -SPD_FRIC_IQ;
    }
    return iq_a;
}

/* 仅齿槽标定期间生效。匀速扫表和位置保持使用不同的最小电流。 */
static float Spd_CalibrationHold(float iq_a)
{
    if ((M0_Param.cog_cal != 0u) && (M0_Param.cog_hold_iq > 0.0f))
    {
        /* 扫表需要维持运动，停在某一格时则应允许保持电流逐步回落。 */
        float hold_a;

        if (M0_Param.cog_spin != 0u)
        {
            /* 仅沿当前给定方向保证最小电流，零速时不注入。 */
            hold_a = M0_Param.cog_hold_iq;
            if (M0_Param.spd_ref > 0.0f)
            {
                if (iq_a < hold_a) { iq_a = hold_a; }
            }
            else if (M0_Param.spd_ref < 0.0f)
            {
                if (iq_a > -hold_a) { iq_a = -hold_a; }
            }
        }
        else
        {
            /* 误差小于 0.008 rad 时按比例减小保持电流，避免零点附近反复换向。 */
            float ratio = fabsf(M0_Param.ang_err) * (1.0f / 0.008f);

            if (ratio > 1.0f) { ratio = 1.0f; }
            hold_a = M0_Param.cog_hold_iq * ratio;

            if (M0_Param.ang_err > 0.0f)
            {
                if (iq_a < hold_a) { iq_a = hold_a; }
            }
            else if (M0_Param.ang_err < 0.0f)
            {
                if (iq_a > -hold_a) { iq_a = -hold_a; }
            }
        }
    }
    return iq_a;
}

/* 10 kHz 速度内环。先计算 PI，再叠加补偿，最后统一限流并进入电流环。 */
void Moto_Speed_PI(float reference_rpm)
{
    const float dt_s = M0_Param.Ts * (float)SPD_LOOP_DIV;
    const float feedback_rpm = Spd_Feedback();
    float kp_a_per_rpm = M0_Param.spd_kp;
    float ki_a_per_rpm_s = M0_Param.spd_ki;
    float iq_limit_a = M0_Param.spd_iq_max;      /* 当前有效电流上限，包含用户设置 */
    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 无感闭环同比缩放，保持穿越频率落在 PLL 带宽 1/3 内 */
        kp_a_per_rpm *= SL_SPD_GAIN_SCALE;
        ki_a_per_rpm_s *= SL_SPD_GAIN_SCALE;

        /* 无感使用独立的较小上限，不能放宽用户原来设得更低的限制。 */
        if (iq_limit_a > SL_SPD_IQ_MAX_A) { iq_limit_a = SL_SPD_IQ_MAX_A; }
    }

    if (!isfinite(reference_rpm) || !isfinite(feedback_rpm) || !isfinite(dt_s) || dt_s <= 0.0f ||
        !isfinite(kp_a_per_rpm) || !isfinite(ki_a_per_rpm_s) || !isfinite(iq_limit_a) || iq_limit_a < 0.0f) {
        Moto_StopInvalidFeedback();
        return;
    }

    float weighted_rpm = Spd_WeightReference(reference_rpm, kp_a_per_rpm, ki_a_per_rpm_s, dt_s);
    if (!isfinite(weighted_rpm)) {
        Moto_StopInvalidFeedback();
        return;
    }
    float iq_a = Spd_Integrate(weighted_rpm - feedback_rpm, reference_rpm, feedback_rpm,
                               kp_a_per_rpm, ki_a_per_rpm_s, iq_limit_a, dt_s);
    iq_a = Spd_Friction(iq_a, reference_rpm);
    iq_a = Spd_CalibrationHold(iq_a);
    if (!isfinite(iq_a)) {
        Moto_StopInvalidFeedback();
        return;
    }
    if (iq_a >  iq_limit_a) iq_a =  iq_limit_a;
    if (iq_a < -iq_limit_a) iq_a = -iq_limit_a;

    M0_Param.Iq_tgt  = iq_a;                /* 电流环目标（内环跟随）*/
    M0_Param.spd_ref = reference_rpm;
    M0_Param.n_cmd_rpm = M0_Param.spd_target_rpm;   /* 上位机显示目标转速 */

    Moto_Current_Loop();                  /* 内环：电流环（含前馈/SVPWM）*/
}

/* 运行与启动前等待共用允许条件。每个电流拍都检查，避免切组后沿用扰动。 */
static uint8_t Spd_SweepAllowed(void)
{
    return M0_Param.spd_en && M0_Param.Mode == Speed_Mode && M0_Param.State == moto_Start &&
           M0_Param.cur_ang_src == CUR_ANG_ENC && M0_Param.spd_target_rpm == SWEEP_BASE_RPM &&
           M0_Param.vofa_grp == VOFA_GRP_SPD && !M0_Param.cog_en && !M0_Param.ang_on &&
           !M0_Param.cog_cal && M0_Param.calib_ok;
}

static void Spd_CheckSweep(void)
{
    if ((M0_Param.sweep_tick || M0_Param.sweep_stable) && !Spd_SweepAllowed()) {
        M0_Param.sweep_tick = M0_Param.sweep_stable = 0u;
    }
}

/* 匀速齿槽标定和低速辅助共用角度斜坡。位置保持只用角差，不加速度前馈。
 * 不启用时让角目标持续跟随实测值，下次切入不会继承上一段的角差。 */
static float Spd_AngleReference(float dt_s)
{
    const float measured_rad = Enc_MechRadDir(M0_Param.enc_dir);
    const float target_rpm = M0_Param.spd_target_rpm;
    const float magnitude_rpm = fabsf(target_rpm);
    const uint8_t calibrating = M0_Param.cog_cal;
    const uint8_t assist = M0_Param.ang_en && magnitude_rpm < M0_Param.ang_rpm_th &&
                           magnitude_rpm > ANG_LO_RPM;
    float reference_rpm, limit_rpm, error_rad;

    if (!calibrating && !assist) {
        M0_Param.ang_tgt = measured_rad;
        M0_Param.ang_on = 0u;
        M0_Param.ang_err = 0.0f;
        return target_rpm;
    }
    if (calibrating && !M0_Param.cog_spin) {
        reference_rpm = 0.0f;
        limit_rpm = COG_HOLD_SPD_MAX;
    } else {
        M0_Param.ang_tgt += (target_rpm / 60.0f) * _2PI * dt_s;
        M0_Param.ang_tgt = foc_wrap_2pi(M0_Param.ang_tgt);
        reference_rpm = target_rpm;
        limit_rpm = M0_Param.ang_spd_max;
    }
    error_rad = foc_wrap_pi(M0_Param.ang_tgt - measured_rad);
    M0_Param.ang_on = 1u;
    M0_Param.ang_err = error_rad;
    reference_rpm += M0_Param.ang_kp * error_rad;
    return _myClamp(reference_rpm, -limit_rpm, limit_rpm);
}

/* 频点由低到高，单位 Hz。每档 2 s，其中前 1.8 s 只取完整周期，
 * 剩余时间保持基速。使用速度拍的整数相位，避免累计浮点相位误差。
 * 停止扫频仅撤销正弦扰动，不会自动把目标从 400 RPM 降到零。 */
static float Spd_SweepReference(float reference_rpm)
{
    static const uint8_t frequency_hz[] = {10,20,30,40,50,60,66,70,74,80,90,100,120,140};
    const uint32_t tone_count = sizeof(frequency_hz) / sizeof(frequency_hz[0]);
    const float speed_error_rpm = g_enc.rpm * M0_Param.enc_dir - SWEEP_BASE_RPM;
    if (M0_Param.sweep_tick) {
        const uint32_t tick = M0_Param.sweep_tick - 1u;
        const uint32_t tone = tick / SWEEP_SLOT_TICKS;
        const uint32_t slot_tick = tick % SWEEP_SLOT_TICKS;
        uint32_t phase, cycles;
        M0_Param.sweep_stable = 0u;
        /* 先校验频点再访问表。失速、接近限流或切入角度辅助均取消试验。 */
        if (tone >= tone_count || reference_rpm != SWEEP_BASE_RPM || M0_Param.ang_on ||
            !(fabsf(speed_error_rpm) < 80.0f) ||
            !(fabsf(M0_Param.Iq_tgt) < 0.95f * M0_Param.spd_iq_max)) {
            M0_Param.sweep_tick = 0u;
            return reference_rpm;
        }
        phase = slot_tick * frequency_hz[tone];
        cycles = SWEEP_ACTIVE_TICKS * frequency_hz[tone] / MOTO_SPEED_HZ;
        if (phase < cycles * MOTO_SPEED_HZ) {
            reference_rpm += SWEEP_AMPLITUDE_RPM *
                sinf((float)(phase % MOTO_SPEED_HZ) * (_2PI / (float)MOTO_SPEED_HZ));
        }
        M0_Param.sweep_tick = (tick + 1u >= tone_count * SWEEP_SLOT_TICKS) ? 0u : tick + 2u;
    } else if (Spd_SweepAllowed() && fabsf(speed_error_rpm) < 30.0f) {
        if (M0_Param.sweep_stable < SWEEP_STABLE_TICKS) ++M0_Param.sweep_stable;
    } else {
        M0_Param.sweep_stable = 0u;
    }
    return reference_rpm;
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

    const float dt_s = M0_Param.Ts * (float)SPD_LOOP_DIV;   /* 外环周期 100µs */

    /* 力矩子模式（命令 0x32）：速度 PI 不参与，Iq 目标直接由 0x21 给 ---- */
    if (M0_Param.spd_en == 0u)
    {
        Moto_Current_Loop();
        return;
    }

    float reference_rpm = Spd_AngleReference(dt_s);
    Moto_Speed_PI(Spd_SweepReference(reference_rpm));
}
