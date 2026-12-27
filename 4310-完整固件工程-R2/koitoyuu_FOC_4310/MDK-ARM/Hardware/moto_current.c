/* 20 kHz 电流内环，每次 ADC 注入组完成调用一次，单轴实例。
 * 指令链：外环/手动目标 → 斜坡 → 可选参考阻尼 → 齿槽前馈 → 电流矢量限幅。
 * 反馈链：角度源 → Clarke/Park → 反馈限速 → 两轴 PI → 解耦 → 电压圆限幅。
 * 每拍最多写一次 PWM。停机和切换角度源后须复位，防止积分和滤波历史串入。
 * 局部量后缀 _a、_v、_rad、_s 分别表示安培、伏特、弧度和秒。 */
#include "Moto_Task.h"
#include "moto_damping.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/* 上电零偏窗口由采样率折算为 25 ms。累计量为 ADC 原码之和，未换算为 A。 */
/* 只有完整的采样窗口才能发布一对新零偏，取消时保留上次测量供诊断。 */
static uint32_t s_offset_sum_a, s_offset_sum_b;
static uint16_t s_offset_count;
#if IC_SOURCE_DIRECT
static uint32_t s_offset_sum_c;
#endif
static volatile uint8_t s_offset_ready;
static float s_id_feedback_a, s_iq_feedback_a;
static uint8_t s_feedback_valid;
static float s_prev_alpha_v, s_prev_beta_v;

/* 捕获代码单独维护，正常控制路径只保留本拍采样与停机两个入口。 */
#include "moto_trace.inc"
/* 给定斜坡的跨拍状态与齿槽渐变计数。停机后从零重建。 */
static uint16_t s_cog_ticks;
static float s_id_ramp_a = 0.0f;
static float s_iq_ramp_a = 0.0f;

/* 仅用于有感力矩模式的给定阶跃实验，默认旁路。独立状态保留原斜坡限速。 */
static volatile uint8_t s_damping_enabled;
static float s_id_smooth_a, s_iq_smooth_a;

uint8_t Moto_Current_SetDamping(uint8_t enabled)
{
    if ((enabled > 1u) || (M0_Param.State != moto_Stop)) { return 0u; }
    s_damping_enabled = enabled;
    return 1u;
}

uint8_t Moto_Current_GetDamping(void)
{
    return s_damping_enabled;
}

/* 电角度一阶低通。系数针对当前 14 极对、20 kHz 整定，移植时需重算。 */
#define ANG_LPF_EN          (1)         /* 1 为启用，切换角度源后由首个有效角初始化 */
#define ANG_LPF_K_PER_RPM   (5.864e-4f) /* = 16π·14/60·50µs */
#define ANG_LPF_K_MIN       (0.002f)    /* 极低速下限（τ≈25ms） */
#define ANG_LPF_K_MAX       (0.600f)    /* 高速上限（≈1000 rpm 以上） */

static float s_angle_rad;
static uint8_t s_angle_valid;       /* 首拍不用上次停机的角度，避免跨零瞬态 */

void Moto_Angle_Reset(void)
{
    s_angle_valid = 0u;
}

static float Moto_Angle_LPF(float angle_rad)
{
#if ANG_LPF_EN
    float cutoff_dt, alpha, delta_rad;

    /* 首拍采用当前码值，避免从零角起步产生人为的相位滞后。 */
    if (!s_angle_valid)
    {
        s_angle_valid = 1u;
        s_angle_rad = angle_rad;
        return angle_rad;
    }

    cutoff_dt = ANG_LPF_K_PER_RPM * fabsf(g_enc.rpm);
    if (cutoff_dt > ANG_LPF_K_MAX) { cutoff_dt = ANG_LPF_K_MAX; }

    alpha = cutoff_dt * (1.0f - 0.5f * cutoff_dt);         /* 1 - exp(-x) 的二阶近似，无量纲 */
    if (alpha < ANG_LPF_K_MIN) { alpha = ANG_LPF_K_MIN; }

    /* 只滤最短角差。例如 359° 到 1° 应当增加 2°，不能反向跳 358°。 */
    delta_rad = angle_rad - s_angle_rad;
    if (delta_rad >  _PI) { delta_rad -= _2PI; }
    if (delta_rad < -_PI) { delta_rad += _2PI; }

    s_angle_rad += alpha * delta_rad;

    if (s_angle_rad >= _2PI) { s_angle_rad -= _2PI; }
    if (s_angle_rad <   0.0f) { s_angle_rad += _2PI; }

    return s_angle_rad;
#else
    return angle_rad;
#endif
}

/* 每拍最多改变 step_a，剩余差值小于一步时精确落在目标。 */
static float Cur_Slew(float present_a, float target_a, float step_a)
{
    if (present_a < target_a) {
        present_a += step_a;
        if (present_a > target_a) present_a = target_a;
    } else if (present_a > target_a) {
        present_a -= step_a;
        if (present_a < target_a) present_a = target_a;
    }
    return present_a;
}

/* 误差用 A，积分状态及返回值用 V。ki 已经乘过电流采样周期。
 * 单轴限幅不能替代后续电压圆限幅，后者还要计入两轴前馈。 */
static float Cur_PI(float target_a, float feedback_a, float kp_v_per_a, float ki_dt_v_per_a,
                    float *integral_v, float voltage_limit_v)
{
    return foc_pi(target_a - feedback_a, kp_v_per_a, ki_dt_v_per_a, integral_v, voltage_limit_v);
}

/* @brief 只清 d/q 积分累加值（不清目标、不动 Ud/Uq） */
void Moto_Current_ClearInteg(void)
{
    M0_Param.cur_i_d = 0.0f;
    M0_Param.cur_i_q = 0.0f;
}

/* 复位运行历史，不修改用户选择的阻尼开关，也不清除已经冻结的捕获。 */
void Moto_Current_Reset(void)
{
    Moto_Current_ClearInteg();

    /* 转速历史由编码器维护，切换电流环时只清本环状态。 */
    s_feedback_valid = 0u;
    s_prev_alpha_v = 0.0f;
    s_prev_beta_v = 0.0f;
    s_cog_ticks = 0u;
    M0_Param.iq_applied_ref = 0.0f;
    Trace_Interrupted();
    M0_Param.cog_comp = 0.0f;
    M0_Param.Ud = 0.0f;
    M0_Param.Uq = 0.0f;

    /* 清除上次输出的电压幅值，避免停机遥测显示旧值。 */
    M0_Param.cur_umag = 0.0f;

    s_id_ramp_a = 0.0f;
    s_iq_ramp_a = 0.0f;
    s_id_smooth_a = 0.0f;
    s_iq_smooth_a = 0.0f;

    /* 角度低通状态一起复位：不清的话重新启动首拍会从上一轮的角度
     * 慢慢爬过来，前几十毫秒的 Park 角是错的。 */
    Moto_Angle_Reset();
}

/* 无感切换时将斜坡锚定到已有 q 轴电流，下一拍从该值继续。 */
void Moto_Current_SetIqRef(float iq_a)
{
    if (!isfinite(iq_a)) { iq_a = 0.0f; }
    s_iq_ramp_a = iq_a;
}

/* 补偿和斜坡叠加后统一限制参考矢量，保留 d/q 方向。 */
static void Cur_LimitReference(float* id_a, float* iq_a)
{
    const float magnitude_sq_a2 = (*id_a) * (*id_a) + (*iq_a) * (*iq_a);
    if (magnitude_sq_a2 > CUR_TGT_MAX_A * CUR_TGT_MAX_A)
    {
        const float scale = CUR_TGT_MAX_A / sqrtf(magnitude_sq_a2);
        *id_a *= scale;
        *iq_a *= scale;
    }
}

/* 选择换相角。测速拟合和位置环的机械角补偿均不进入 Park 变换。 */
static void Cur_SelectAngle(float dt_s)
{
    if (M0_Param.cur_ang_src == CUR_ANG_ENC)
    {
        M0_Param.wt = Moto_Angle_LPF(Moto_EncTheta());

        /* 编码器给机械 RPM。乘极对数和方向，得到带符号的电角速度 rad/s。 */
        M0_Param.w = (g_enc.rpm / 60.0f) * _2PI * M0_Param.Pole * M0_Param.enc_dir;
        if (M0_Param.Mode == Current_Mode)
        {
            M0_Param.n_cmd_rpm = 0.0f;
        }
    }
    else if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* SMO 观测角闭环（第二阶段，起 0x67 切入） */
        float angle_rad = SMO.theta_e - M0_Param.smo_zero_off - g_sl_align_off;
        angle_rad = foc_wrap_2pi(angle_rad);

        /* 从开环切入观测角时逐拍衰减对齐差，避免直接跳到新的坐标系。 */
        if (g_sl_align_off > 0.0f)
        {
            g_sl_align_off *= SL_ALIGN_DECAY;
            if (g_sl_align_off < SL_ALIGN_EPS) { g_sl_align_off = 0.0f; }
        }
        else if (g_sl_align_off < 0.0f)
        {
            g_sl_align_off *= SL_ALIGN_DECAY;
            if (g_sl_align_off > -SL_ALIGN_EPS) { g_sl_align_off = 0.0f; }
        }

        M0_Param.wt = angle_rad;
        M0_Param.w  = SMO.omega_e;

        M0_Param.n_cmd_rpm = M0_Param.spd_target_rpm;
    }
    else
    {
        /* 开环角：角度自己积分（ALIGN → 按斜率升频 → 匀速）。 */
        M0_Param.ol_t += dt_s;

        if ((M0_Param.Mode == IF_Mode) || (M0_Param.Mode == SL_Speed_Mode))
        {
            const float target_rad_s = _2PI * (M0_Param.if_target_rpm * M0_Param.Pole / 60.0f);
#if (IF_RAMP_BYPASS_IF != 0u)
            /* 阶跃模式——dw_step 给得比目标本身还大，一拍就到。
             * ALIGN 段不受影响（它自己把 ol_w 钉 0），转子初定位照旧。 */
            Moto_OpenLoop_Stage(target_rad_s, fabsf(target_rad_s) + 1.0f);
#else
            Moto_OpenLoop_Stage(target_rad_s,
                                _2PI * (M0_Param.if_acc_rpm_s * M0_Param.Pole / 60.0f) * dt_s);
#endif
        }
        else
        {
            Moto_OpenLoop_Stage(_2PI * M0_Param.ol_f_e_hz,
                                _2PI * M0_Param.ol_accel_hz_s * dt_s);
        }

        Moto_OpenLoop_Angle(dt_s);
    }
}

/* 在 dq 坐标中限制采样突变。首拍建立历史，停机后重新建立。 */
static void Cur_FilterFeedback(void)
{
    float limit_a = CUR_I_SLEW_A_PER_TICK;
    if (s_feedback_valid != 0u)
    {
        float delta_a = M0_Param.Id - s_id_feedback_a;
        if (delta_a >  limit_a) M0_Param.Id = s_id_feedback_a + limit_a;
        if (delta_a < -limit_a) M0_Param.Id = s_id_feedback_a - limit_a;
        delta_a = M0_Param.Iq - s_iq_feedback_a;
        if (delta_a >  limit_a) M0_Param.Iq = s_iq_feedback_a + limit_a;
        if (delta_a < -limit_a) M0_Param.Iq = s_iq_feedback_a - limit_a;
    }
    s_id_feedback_a = M0_Param.Id;  s_iq_feedback_a = M0_Param.Iq;
    s_feedback_valid = 1u;
}

/* 速度模式由速度 PI 直接给定。位置、力矩和开环模式保留原电流斜率限制。 */
static void Cur_RampReference(float step_a)
{
    float id_ref_a, iq_ref_a;
    id_ref_a = M0_Param.Id_tgt;
    iq_ref_a = M0_Param.Iq_tgt;

    /* 开环对齐只给 d 轴电流，q 轴清零。此阶段不使用外部转矩目标。 */
    if ((M0_Param.cur_ang_src == CUR_ANG_OL) && (M0_Param.ol_stage == OL_ALIGN))
    {
        id_ref_a = (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode) ? M0_Param.if_align : M0_Param.ol_align_i_a;
        iq_ref_a = 0.0f;
    }

    if ((M0_Param.Mode == Speed_Mode) || (M0_Param.Mode == SL_Speed_Mode))
    {
        s_id_ramp_a = id_ref_a;
        s_iq_ramp_a = iq_ref_a;
    }
    else
    {
        s_id_ramp_a = Cur_Slew(s_id_ramp_a, id_ref_a, step_a);
        s_iq_ramp_a = Cur_Slew(s_iq_ramp_a, iq_ref_a, step_a);
    }
}

/* 有效表由 Cog_Comp 查表。手动开关在 10 ms 内渐变；失去适用条件时
 * 立即撤销前馈，防止在标定时把已有补偿再次写进新表。 */
static void Cur_UpdateCogging(void)
{
#if COG_ENABLE
    if (M0_Param.cog_cal || M0_Param.cur_ang_src != CUR_ANG_ENC ||
        (M0_Param.Mode != Speed_Mode && M0_Param.Mode != Position_Mode &&
         M0_Param.Mode != Current_Mode))
    {
        s_cog_ticks = 0u;
    }
    else if (M0_Param.cog_en)
    {
        if (s_cog_ticks < COG_RAMP_TICKS) ++s_cog_ticks;
    }
    else if (s_cog_ticks) --s_cog_ticks;
    M0_Param.cog_comp = s_cog_ticks ?
        _myClamp(Cog_Comp(), -COG_MAX_COMP_A, COG_MAX_COMP_A) *
        ((float)s_cog_ticks * (1.0f / COG_RAMP_TICKS)) : 0.0f;
#else
    M0_Param.cog_comp = 0.0f;
#endif
}

/* 仅平滑有感力矩模式的手动给定，不平滑反馈和齿槽前馈。 */
static void Cur_ApplyDamping(float *id_a, float *iq_a)
{
    if ((s_damping_enabled != 0u) && (M0_Param.Mode == Current_Mode) &&
        (M0_Param.cur_ang_src == CUR_ANG_ENC))
    {
        /* 20 kHz 下极点 0.70，时间常数约 140 µs。仅平滑手动给定，
         * 保留原 PI、反馈、齿槽前馈和矢量限幅。停机直接复位，无滤波尾流。 */
        s_id_smooth_a += 0.30f * (*id_a - s_id_smooth_a);
        s_iq_smooth_a += 0.30f * (*iq_a - s_iq_smooth_a);
        *id_a = s_id_smooth_a;
        *iq_a = s_iq_smooth_a;
    }
}

/* 电压前馈使用限幅后的电流参考，补偿交叉耦合和反电势。 */
static void Cur_FeedForward(float id_ref_a, float iq_ref_a)
{
#if CUR_FF_ENABLE
    {
        const float omega_e_rad_s = M0_Param.w;  /* 电角速度 rad/s，电感 H、磁链 Wb */
        M0_Param.Uq += omega_e_rad_s * (M0_Param.Ls * id_ref_a + MOTOR_PSI_F);
        M0_Param.Ud += -CUR_FF_DECOUPLE_SIGN * omega_e_rad_s * M0_Param.Ls * iq_ref_a;
    }
#else
    (void)id_ref_a;
    (void)iq_ref_a;
#endif
}

/* 对 PI 与前馈的总输出做圆形限幅，把饱和电压差反算回两轴积分器。 */
static void Cur_LimitVoltage(float voltage_limit_v)
{
    float magnitude_v, scale;
    magnitude_v = sqrtf((M0_Param.Ud * M0_Param.Ud) + (M0_Param.Uq * M0_Param.Uq));
    if (magnitude_v > voltage_limit_v)
    {
        scale = voltage_limit_v / magnitude_v;
        M0_Param.cur_i_d += (M0_Param.Ud * scale - M0_Param.Ud) * CUR_AW_BACK;
        M0_Param.cur_i_q += (M0_Param.Uq * scale - M0_Param.Uq) * CUR_AW_BACK;
        M0_Param.Ud *= scale;
        M0_Param.Uq *= scale;
        magnitude_v = voltage_limit_v;                            /* 限幅后的真实值 */
    }
    M0_Param.cur_umag = magnitude_v;
}

/* 用上拍电压更新观测器。0x5C 请求的偏置试验只在观测器开启时累计。 */
static void Cur_UpdateObserver(float dt_s)
{
    if (M0_Param.smo_en != 0u)
    {
        SMO_Update(s_prev_alpha_v, s_prev_beta_v,
                   M0_Param.Ialpha, M0_Param.Ibeta, dt_s);
        s_prev_alpha_v = M0_Param.Ualpha;
        s_prev_beta_v = M0_Param.Ubeta;

        /* SMO 零偏校准（0x5C 触发）：恒速下累计 2s 的 (θ̂−wt) 均值 */
        if (M0_Param.smo_cal_on != 0u)
        {
            float error_rad = SMO.theta_e - M0_Param.wt;
            error_rad = foc_wrap_pi(error_rad);
            M0_Param.smo_cal_sum += error_rad;
            M0_Param.smo_cal_cnt++;
            if (M0_Param.smo_cal_cnt >= SMO_BIAS_TICKS)   /* 按电流采样率累计 2 s */
            {
                M0_Param.smo_zero_off = M0_Param.smo_cal_sum / (float)M0_Param.smo_cal_cnt;
                M0_Param.smo_cal_on   = 0u;
                M0_Param.smo_cal_cnt  = 0u;
                M0_Param.smo_cal_sum  = 0.0f;
            }
        }
    }
}

/* 电流环唯一入口，每个有效控制拍执行一次。保护失败时禁止继续调制。 */
void Moto_Current_Loop(void)
{
    const float dt_s = M0_Param.Ts;
    const float voltage_limit_v = M0_Param.DC * _SQRT3_div_3;
    const float step_a = CUR_REF_SLEW_A_PER_S * dt_s;
    float id_ref_a, iq_ref_a;

    /* 在读取新样本后判定反馈时效，失效当拍停止，恢复后需重新启动。 */
    Enc_Update();
    if ((M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        ((M0_Param.calib_ok == 0u) || (Enc_IsHealthy() == 0u)))
    {
        Moto_StopInvalidFeedback();
        return;
    }

    /* 防止无效采样周期、母线配置或指令进入角度积分和 PWM 除法。
     * 这里的 DC 是控制模型母线值，不替代硬件欠压和过压检测。 */
    if (!isfinite(dt_s) || dt_s <= 0.0f || !isfinite(voltage_limit_v) || voltage_limit_v <= 0.0f ||
        !isfinite(M0_Param.Id_tgt) || !isfinite(M0_Param.Iq_tgt) ||
        !isfinite(M0_Param.cur_kp) || !isfinite(M0_Param.cur_ki)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Cur_SelectAngle(dt_s);
    if (!isfinite(M0_Param.wt) || !isfinite(M0_Param.w)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Moto_DSP(&M0_Param);
    /* 在斜率钳位之前检查，避免把无穷大的采样误当作正常跳变。 */
    if (!isfinite(M0_Param.Id) || !isfinite(M0_Param.Iq)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Cur_FilterFeedback();

    Cur_RampReference(step_a);
    Cur_UpdateCogging();
    id_ref_a = s_id_ramp_a;
    iq_ref_a = s_iq_ramp_a;
    Cur_ApplyDamping(&id_ref_a, &iq_ref_a);
    iq_ref_a += M0_Param.cog_comp;
    if (!isfinite(id_ref_a) || !isfinite(iq_ref_a)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Cur_LimitReference(&id_ref_a, &iq_ref_a);
    M0_Param.iq_applied_ref = iq_ref_a;

    M0_Param.Ud = Cur_PI(id_ref_a, M0_Param.Id, M0_Param.cur_kp, M0_Param.cur_ki,
                         &M0_Param.cur_i_d, voltage_limit_v);
    M0_Param.Uq = Cur_PI(iq_ref_a, M0_Param.Iq,
                         M0_Param.cur_kp, M0_Param.cur_ki, &M0_Param.cur_i_q, voltage_limit_v);
    Cur_FeedForward(id_ref_a, iq_ref_a);
    Cur_LimitVoltage(voltage_limit_v);
    /* 饱和保护只约束有效数值。遇到非有限输出时禁止转换为定时器计数。 */
    if (!isfinite(M0_Param.Ud) || !isfinite(M0_Param.Uq) ||
        !isfinite(M0_Param.cur_i_d) || !isfinite(M0_Param.cur_i_q)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Moto_upDate(&M0_Param);

    /* 更新 PWM 后才取样，冻结记录包含本拍实际施加的电流参考。 */
    Trace_OnControlTick(id_ref_a, iq_ref_a);
    Cur_UpdateObserver(dt_s);
}

uint8_t Moto_CurrentOffsetReady(void)
{
    return (uint8_t)((s_offset_ready != 0u) && (Moto_SamplingReady() != 0u));
}

/* 用当前板级增益检查零点两侧能否覆盖已配置的电流参考范围。 */
static uint8_t OffsetInRange(float offset, float gain)
{
    float margin = CUR_TGT_MAX_A / (ADCi_2_A * gain);
    return (uint8_t)((offset >= margin) && (offset <= ADC_MaxVal - margin));
}

void Moto_Current_Offset_Calib(void)
{
    const uint32_t raw_a = ADC_Get_I_A();
    const uint32_t raw_b = ADC_Get_I_B();
    float offset_a, offset_b;
#if IC_SOURCE_DIRECT
    const uint32_t raw_c = ADC_Get_I_C();
    float offset_c;
    if ((raw_c == 0u) || (raw_c >= (uint32_t)ADC_MaxVal)) { goto invalid; }
    s_offset_sum_c += raw_c;
#endif
    if ((raw_a == 0u) || (raw_b == 0u) || (raw_a >= (uint32_t)ADC_MaxVal) ||
        (raw_b >= (uint32_t)ADC_MaxVal)) { goto invalid; }

    s_offset_sum_a += raw_a;
    s_offset_sum_b += raw_b;
    if (++s_offset_count < OFFSET_SAMPLE_COUNT) { return; }

    offset_a = (float)s_offset_sum_a / (float)OFFSET_SAMPLE_COUNT;
    offset_b = (float)s_offset_sum_b / (float)OFFSET_SAMPLE_COUNT;
    if ((OffsetInRange(offset_a, I_SENSE_GAIN_A) == 0u) ||
        (OffsetInRange(offset_b, I_SENSE_GAIN_B) == 0u)) { goto invalid; }
#if IC_SOURCE_DIRECT
    offset_c = (float)s_offset_sum_c / (float)OFFSET_SAMPLE_COUNT;
    if (OffsetInRange(offset_c, I_SENSE_GAIN_C) == 0u) { goto invalid; }
    M0_Param.ADC_offet_Ic = offset_c;
#else
    M0_Param.ADC_offet_Ic = 0.0f;
#endif
    M0_Param.ADC_offet_Ia = offset_a;
    M0_Param.ADC_offet_Ib = offset_b;
    s_offset_ready = 1u;
    g_stop_reason = 6u;
    Moto_Set_State(moto_Stop);
    return;

invalid:
    g_stop_reason = 9u;
    Moto_Set_State(moto_Stop);
}

/* 停止采样或重新校准时撤销旧结果，禁止跨初始化复用。 */
void Moto_InvalidateCurrentOffset(void)
{
    s_offset_ready = 0u;
    s_offset_count = 0u;
    s_offset_sum_a = 0u;
    s_offset_sum_b = 0u;
#if IC_SOURCE_DIRECT
    s_offset_sum_c = 0u;
#endif
}

/* 仅在停机时启动。先清本次测量的私有状态，最后发布 Calib，避免首拍竞争。 */
void Moto_Calib_Restart(void)
{
    if ((M0_Param.State != moto_Stop) || (Moto_SamplingReady() == 0u) ||
        (Vofa_ProtoStopPending() != 0u)) { return; }
    Moto_InvalidateCurrentOffset();
    Moto_Set_State(moto_Calib);
}
