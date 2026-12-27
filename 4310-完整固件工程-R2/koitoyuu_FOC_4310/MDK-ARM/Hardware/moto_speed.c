/*============================================================================
 * 文件    moto_speed.c    速度给定、速度 PI 与扫频试验
 * 入口    Moto_Speed_Loop()
 * 有感速度入口按电流拍调用，默认每两拍执行速度 PI。
 * 位置和无感速度直接复用 Moto_Speed_PI，不经过有感低速辅助与扫频。
 *
 * 信号路径  转速参考（rpm）→ 给定加权 → 减速度反馈 → PI 与积分回算 → 前馈及保持修正 → Iq_tgt（A）。
 * 调试      组 3 的 CH0 为指令目标，CH2 为传入 PI 的参考，CH5 为积分电流。
 *           位置和无感速度模式直接调用 Moto_Speed_PI，调用方负责分频。
 *
 * 函数索引
 *   Moto_Speed_Loop()                调度有感速度外环和每拍电流内环
 *   Moto_Speed_PI()                  由速度误差生成受限的 Iq 目标并执行电流环
 *   Spd_Feedback()                   选择速度反馈并按模式应用编码器误差补偿
 *   Spd_WeightReference()            按 β 权重混合直接给定和低通给定
 *   Spd_Integrate()                  计算速度 PI 并用限流差值修正积分
 *   Spd_Friction()                   按速度给定的方向叠加库仑摩擦前馈
 *   Spd_CalibrationHold()            在齿槽标定期间施加最小保持电流
 *   Spd_SweepAllowed()               判断运行模式和上报条件是否允许维持扫频
 *   Spd_CheckSweep()                 在速度分频之前检查是否应撤销试验
 *   Spd_AngleReference()             按标定或低速辅助条件生成速度给定
 *   Spd_SweepReference()             按速度拍生成扫频扰动或累计基速稳定时间
 ============================================================================*/

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/***********************************************************
 * 函数名  Spd_Feedback()
 * @brief  选择速度反馈并按模式应用编码器误差补偿
 * @return 有符号机械转速，单位 RPM。
 * @note   SMO 使用观测转速。有感速度和位置分别检查各自开关、表有效性与方向。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Spd_WeightReference()
 * @brief  按 β 权重混合直接给定和低通给定
 * @param  reference_rpm 为外环给定，kp_a_per_rpm、ki_a_per_rpm_s 为速度 PI 增益，dt_s 为速度周期。
 * @return 加权后的机械转速，单位 RPM。
 * @note   仅纯有感速度模式且非标定、非角度辅助时参与。旁路时同步滤波历史。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Spd_Integrate()
 * @brief  计算速度 PI 并用限流差值修正积分
 * @param  err_rpm 为加权误差，reference_rpm 和 feedback_rpm 用于判断回零制动。
 * @return 更新 spd_integ，返回补偿前的 q 轴电流指令，单位 A。
 * @note   kp_a_per_rpm、ki_a_per_rpm_s 为 PI 增益，dt_s 是速度周期，iq_limit_a 是对称限幅。
 ***********************************************************/
static float Spd_Integrate(float err_rpm, float reference_rpm, float feedback_rpm,
                           float kp_a_per_rpm, float ki_a_per_rpm_s, float iq_limit_a, float dt_s)
{
    /* 用上拍积分预估电流。上限饱和时 limited − unlimited 为负，将积分往回拉。
     * 回算针对速度 PI 自身的电流限值，后面的摩擦前馈和保持修正不参与该差值。 */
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

/***********************************************************
 * 函数名  Spd_Friction()
 * @brief  按速度给定的方向叠加库仑摩擦前馈
 * @param  iq_a 为 PI 输出，reference_rpm 为给定机械转速。
 * @return 叠加后的电流，单位 A。默认幅值为零，低速死区内旁路。
 ***********************************************************/
static float Spd_Friction(float iq_a, float reference_rpm)
{
    if ((SPD_FRIC_IQ > 0.0f) && (fabsf(reference_rpm) > SPD_FRIC_MIN))
    {
        iq_a += (reference_rpm > 0.0f) ? SPD_FRIC_IQ : -SPD_FRIC_IQ;
    }
    return iq_a;
}

/***********************************************************
 * 函数名  Spd_CalibrationHold()
 * @brief  在齿槽标定期间施加最小保持电流
 * @param  iq_a 为已计算的 q 轴指令，单位 A。
 * @return 按当前扫表方向或角误差修正后的电流，单位 A。
 * @note   只有 cog_cal 和正的 cog_hold_iq 同时成立才参与，静态保持时随误差衰减。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_Speed_PI()
 * @brief  由速度误差生成受限的 Iq 目标并执行电流环
 * @param  reference_rpm 为本拍速度给定，单位机械 RPM。
 * 输出    更新 spd_ref、spd_integ、Iq_tgt 及显示用 n_cmd_rpm。
 * @note   无感源单独缩放增益和限流。检测到无效反馈、增益或控制结果时停机。
 ***********************************************************/
void Moto_Speed_PI(float reference_rpm)
{
    const float dt_s = M0_Param.Ts * (float)SPD_LOOP_DIV;
    const float feedback_rpm = Spd_Feedback();
    float kp_a_per_rpm = M0_Param.spd_kp;
    float ki_a_per_rpm_s = M0_Param.spd_ki;
    float iq_limit_a = M0_Param.spd_iq_max;      /* 当前有效电流上限，包含用户设置 */
    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 无感闭环同时缩放比例和积分增益，减小对观测速度瞬态的响应。 */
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
    /* 加权给定用于计算误差，原始参考保留给制动条件和前馈方向判断。 */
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

/***********************************************************
 * 函数名  Spd_SweepAllowed()
 * @brief  判断运行模式和上报条件是否允许维持扫频
 * @return 1 表示基础条件满足，0 表示不满足。
 * @note   稳定计时、转速偏差和限流裕量另行判断。此函数不会开始扫频。
 ***********************************************************/
static uint8_t Spd_SweepAllowed(void)
{
    return M0_Param.spd_en && M0_Param.Mode == Speed_Mode && M0_Param.State == moto_Start &&
           M0_Param.cur_ang_src == CUR_ANG_ENC && M0_Param.spd_target_rpm == SWEEP_BASE_RPM &&
           M0_Param.vofa_grp == VOFA_GRP_SPD && !M0_Param.cog_en && !M0_Param.ang_on &&
           !M0_Param.cog_cal && M0_Param.calib_ok;
}

/***********************************************************
 * 函数名  Spd_CheckSweep()
 * @brief  在速度分频之前检查是否应撤销试验
 * 输出    条件失效时清除扫频进度和稳定计数，不改基础转速。
 ***********************************************************/
static void Spd_CheckSweep(void)
{
    if ((M0_Param.sweep_tick || M0_Param.sweep_stable) && !Spd_SweepAllowed()) {
        M0_Param.sweep_tick = M0_Param.sweep_stable = 0u;
    }
}

/***********************************************************
 * 函数名  Spd_AngleReference()
 * @brief  按标定或低速辅助条件生成速度给定
 * @param  dt_s 为本次速度环周期，单位 s。
 * @return 叠加机械角误差修正并限速后的给定，单位 RPM。
 * @note   静态保持时只用角差。未启用角度辅助时同步实测角并返回原目标。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Spd_SweepReference()
 * @brief  按速度拍生成扫频扰动或累计基速稳定时间
 * @param  reference_rpm 为叠加前的给定，单位 RPM。
 * @return 当前频点的速度给定，未启动或撤销时返回传入值。
 * @note   14 档，每档 2 s，前 1.8 s 内取完整正弦周期。扫频结束仍保持基速。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_Speed_Loop()
 * @brief  调度有感速度外环和每拍电流内环
 * 输出    分频到期且速度外环开启时生成速度参考并调用共享 PI。
 * @note   先检查扫频撤销条件。分频未到或手动力矩子模式只执行电流环。
 ***********************************************************/
void Moto_Speed_Loop(void)
{
    Spd_CheckSweep();
    /* 按 SPD_LOOP_DIV 分频。未到速度拍时仍以已有目标执行一次电流环。 */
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
