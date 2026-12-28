/*============================================================================
 * 文件    moto_current.c    有感电流环与电流零偏校准
 * 入口    Moto_Current_Loop()
 * ADC 每完成一组注入采样执行一次，默认周期 50 µs。
 * Id_tgt/Iq_tgt 是目标，iq_applied_ref 是补偿和限幅后的 q 轴参考，Id/Iq 是反馈。
 *
 * 信号路径  Id_tgt/Iq_tgt → 参考斜坡 → 可选阻尼 → q 轴齿槽补偿 → 电流矢量限幅。
 *           参考与反馈相减 → d/q 独立 PI → 电压前馈 → 电压矢量限幅 → PWM。
 * 调试      组 2 的 CH3 是 Iq_tgt。要看真正送入 PI 的参考，请对照组 9 的 CH9。
 *
 * 函数索引
 *   Moto_Current_Loop()              执行一拍电流闭环并在输出有效时更新 PWM
 *   Moto_Current_SetDamping()        停机时设置手动电流参考的平滑开关
 *   Moto_Current_GetDamping()        读取参考阻尼的配置值
 *   Moto_Angle_Reset()               使电角度低通的上一拍历史失效
 *   Moto_Angle_LPF()                 按转速调整低通权重并滤除电角度抖动
 *   Cur_Slew()                       将单轴参考向目标推进一步
 *   Cur_PI()                         由单轴电流误差计算电压指令
 *   Moto_Current_ClearInteg()        清零 d、q 两轴电压积分状态
 *   Moto_Current_Reset()             清理本次运行的积分、斜坡、滤波和补偿状态
 *   Moto_Current_SetIqRef()          用给定电流初始化 q 轴斜坡状态
 *   Moto_Current_Rotate()           交接时同步旋转电流反馈历史和积分电压
 *   Cur_LimitReference()             按最大参考电流等比例缩放 dq 矢量
 *   Cur_SelectAngle()                按角度源生成本拍的换相角和电角速度
 *   Cur_FilterFeedback()             分别限制 d、q 轴反馈的单拍突变
 *   Cur_RampReference()              选择对齐或运行电流并更新给定斜坡
 *   Cur_UpdateCogging()              计算本拍要叠加的抗齿槽电流
 *   Cur_ApplyDamping()               平滑有感手动电流模式的阶跃给定
 *   Cur_FeedForward()                向两轴 PI 输出叠加解耦与反电势前馈
 *   Cur_LimitVoltage()               限制总电压矢量并反算两轴积分修正
 *   Moto_BiasReady()                 检查原码、转速、反电势及锁相质量
 *   Cur_CollectBias()                统计连续稳速样本的圆周均值
 *   Cur_UpdateObserver()             以先前电压与本拍电流推进滑模观测器
 *   Moto_CurrentOffsetReady()        检查采样链和电流零偏是否都已就绪
 *   OffsetInRange()                  检查零点两侧的 ADC 余量能否覆盖设定电流
 *   Moto_Current_Offset_Calib()      在零偏校准状态处理一拍 ADC 原始值
 *   Moto_InvalidateCurrentOffset()   撤销旧零偏的可用标志并清空累加窗口
 *   Moto_Calib_Restart()             在满足条件时启动新一轮电流零偏校准
 ============================================================================*/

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
float g_sl_id_ref_a;
static float s_id_ramp_a = 0.0f;
static float s_iq_ramp_a = 0.0f;

/* 仅用于有感力矩模式的给定阶跃实验，默认旁路。独立状态保留原斜坡限速。 */
static volatile uint8_t s_damping_enabled;
static float s_id_smooth_a, s_iq_smooth_a;

/***********************************************************
 * 函数名  Moto_Current_SetDamping()
 * @brief  停机时设置手动电流参考的平滑开关
 * @param  enabled 为 0 旁路、1 开启。只修改 RAM。
 * @return 1 表示已设置，非停机状态或参数不合法返回 0。
 ***********************************************************/
uint8_t Moto_Current_SetDamping(uint8_t enabled)
{
    if ((enabled > 1u) || (M0_Param.State != moto_Stop)) { return 0u; }
    s_damping_enabled = enabled;
    return 1u;
}

/***********************************************************
 * 函数名  Moto_Current_GetDamping()
 * @brief  读取参考阻尼的配置值
 * @return 0 为关闭，1 为开启。
 * @note   返回的是配置。只有有感手动电流模式实际执行平滑。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_Angle_Reset()
 * @brief  使电角度低通的上一拍历史失效
 * 输出    下一次滤波直接采用新角度。
 * @note   不修改编码器零点、方向或位置环的机械角。
 ***********************************************************/
void Moto_Angle_Reset(void)
{
    s_angle_valid = 0u;
}

/***********************************************************
 * 函数名  Moto_Angle_LPF()
 * @brief  按转速调整低通权重并滤除电角度抖动
 * @param  angle_rad 为已归一化的换相电角度，单位 rad。
 * @return 供 Park 变换使用的电角度，单位 rad。
 * @note   沿最短角差更新，跨越零点时避免绕行整圈。关闭滤波时原样返回。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_Slew()
 * @brief  将单轴参考向目标推进一步
 * @param  present_a 为上拍参考，target_a 为目标，step_a 为每拍最大变化量，单位 A。
 * @return 本拍参考，单位 A。剩余变化量不足一步时直接取目标。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_PI()
 * @brief  由单轴电流误差计算电压指令
 * @param  target_a、feedback_a 为参考和实测电流。kp_v_per_a 为比例增益。
 * @return 单轴电压，单位 V。integral_v 指向该轴独立的积分状态。
 * @note   ki_dt_v_per_a 已包含采样周期，不能重复乘 dt。voltage_limit_v 为单轴限值。
 ***********************************************************/
static float Cur_PI(float target_a, float feedback_a, float kp_v_per_a, float ki_dt_v_per_a,
                    float *integral_v, float voltage_limit_v)
{
    return foc_pi(target_a - feedback_a, kp_v_per_a, ki_dt_v_per_a, integral_v, voltage_limit_v);
}

/***********************************************************
 * 函数名  Moto_Current_ClearInteg()
 * @brief  清零 d、q 两轴电压积分状态
 * 输出    只写 cur_i_d 和 cur_i_q，不清给定、反馈历史或 Ud/Uq。
 ***********************************************************/
void Moto_Current_ClearInteg(void)
{
    M0_Param.cur_i_d = 0.0f;
    M0_Param.cur_i_q = 0.0f;
}

/***********************************************************
 * 函数名  Moto_Current_Reset()
 * @brief  清理本次运行的积分、斜坡、滤波和补偿状态
 * 输出    清除输出电压与观测器输入历史，终止尚未完成的录波。
 * @note   已冻结记录和阻尼开关保留。此函数本身不操作定时器。
 ***********************************************************/
void Moto_Current_Reset(void)
{
    Moto_Current_ClearInteg();

    /* 转速历史由编码器维护，切换电流环时只清本环状态。 */
    s_feedback_valid = 0u;
    s_prev_alpha_v = 0.0f;
    s_prev_beta_v = 0.0f;
    s_cog_ticks = 0u;
    g_sl_id_ref_a = 0.0f;
    M0_Param.iq_applied_ref = 0.0f;
    M0_Param.cog_test_ticks = 0u;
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

/***********************************************************
 * 函数名  Moto_Current_SetIqRef()
 * @brief  用给定电流初始化 q 轴斜坡状态
 * @param  iq_a 为交接时的电流，单位 A。非有限输入按零处理。
 * 输出    写入 s_iq_ramp_a，不直接写入 PWM。
 ***********************************************************/
void Moto_Current_SetIqRef(float iq_a)
{
    if (!isfinite(iq_a)) { iq_a = 0.0f; }
    s_iq_ramp_a = iq_a;
}

/***********************************************************
 * 函数名  Moto_Current_Rotate()
 * @brief  在 Park 坐标轴额外转动时保持反馈历史与电压矢量的物理方向
 * @param  step_rad 为本拍释放的交接角，单位电角 rad，不含正常转子运动。
 * @note   只在 100 ms 交接内调用。单拍最大 1.5π/2000 rad，用小角近似。
 *         反电势前馈在 q 轴，随积分电压一起旋转后再扣除。等电感解耦随参考旋转。
 ***********************************************************/
void Moto_Current_Rotate(float step_rad)
{
    const float sn = step_rad;
    const float cs = 1.0f - 0.5f * step_rad * step_rad;
    const float old_d = s_id_feedback_a;
    const float ud = M0_Param.cur_i_d;
#if CUR_FF_ENABLE
    const float emf_v = M0_Param.w * MOTOR_PSI_F;
#else
    const float emf_v = 0.0f;
#endif
    const float uq = M0_Param.cur_i_q + emf_v;

    s_id_feedback_a = cs * old_d + sn * s_iq_feedback_a;
    s_iq_feedback_a = cs * s_iq_feedback_a - sn * old_d;
    M0_Param.cur_i_d = cs * ud + sn * uq;
    M0_Param.cur_i_q = cs * uq - sn * ud - emf_v;
}

/***********************************************************
 * 函数名  Cur_LimitReference()
 * @brief  按最大参考电流等比例缩放 dq 矢量
 * @param  id_a、iq_a 分别指向 d、q 轴电流参考，单位 A。
 * 输出    原地更新两轴。矢量未超出 CUR_TGT_MAX_A 时保持不变。
 * @note   对补偿叠加后的总参考限幅，保持电流方向。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_SelectAngle()
 * @brief  按角度源生成本拍的换相角和电角速度
 * @param  dt_s 为电流周期，单位 s。
 * 输出    写入 wt（rad）和 w（rad/s），开环时同时推进启动阶段。
 * @note   编码器路径用电角度低通，无感路径扣除零偏和切换对齐差，开环路径积分。
 ***********************************************************/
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
        /* 使用观测角，扣除静态偏置和切换对齐量。 */
        float angle_rad = SMO.theta_e - M0_Param.smo_zero_off - g_sl_align_off;
        angle_rad = foc_wrap_2pi(angle_rad);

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
            const float target_rad_s = _2PI * (Moto_SL_OpenTarget() * M0_Param.Pole / 60.0f);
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

/***********************************************************
 * 函数名  Cur_FilterFeedback()
 * @brief  分别限制 d、q 轴反馈的单拍突变
 * 输出    更新 Id、Iq 及对应历史，单位 A。
 * @note   首拍直接建立历史。限幅针对反馈跳变，与目标电流斜坡分开。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_RampReference()
 * @brief  选择对齐或运行电流并更新给定斜坡
 * @param  step_a 为一拍允许的电流变化，单位 A。
 * 输出    写入 s_id_ramp_a 和 s_iq_ramp_a。
 * @note   有感速度和已切入 SMO 的速度环直接使用 PI 给定。两种 I/F 入口均保留斜坡。
 ***********************************************************/
static void Cur_RampReference(float step_a)
{
    float id_ref_a, iq_ref_a;
    id_ref_a = Trace_IdTarget();
    iq_ref_a = M0_Param.Iq_tgt;

    /* 开环对齐只给 d 轴电流，q 轴清零。此阶段不使用外部转矩目标。 */
    if ((M0_Param.cur_ang_src == CUR_ANG_OL) && (M0_Param.ol_stage == OL_ALIGN))
    {
        id_ref_a = (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode) ? M0_Param.if_align : M0_Param.ol_align_i_a;
        iq_ref_a = 0.0f;
    }

    if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* 速度 PI 输出为转子系转矩电流，转换后送往本拍实际 Park 坐标系。 */
        Moto_SL_Reference(&id_ref_a, &iq_ref_a);
    }
    if ((M0_Param.Mode == Speed_Mode) || (M0_Param.cur_ang_src == CUR_ANG_SMO))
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

/***********************************************************
 * 函数名  Cur_UpdateCogging()
 * @brief  计算本拍要叠加的抗齿槽电流
 * 输出    写入 cog_comp，单位 A。此处不直接更改 Iq_tgt。
 * @note   手动开关按 10 ms 渐变。离开适用模式或进入齿槽标定时立即撤销。
 ***********************************************************/
static void Cur_UpdateCogging(void)
{
#if COG_ENABLE
    if (M0_Param.cog_cal || M0_Param.cur_ang_src != CUR_ANG_ENC ||
        (M0_Param.Mode != Speed_Mode && M0_Param.Mode != Position_Mode &&
         M0_Param.Mode != Current_Mode))
    {
        s_cog_ticks = 0u;
    }
    else if (M0_Param.cog_en || BENCH_COG_ACTIVE(M0_Param))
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

/***********************************************************
 * 函数名  Cur_ApplyDamping()
 * @brief  平滑有感手动电流模式的阶跃给定
 * @param  id_a、iq_a 指向斜坡后的参考，单位 A。
 * 输出    原地返回本拍平滑值。未满足条件时保持输入。
 * @note   在加入齿槽电流之前调用，避免滤掉补偿信号。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_FeedForward()
 * @brief  向两轴 PI 输出叠加解耦与反电势前馈
 * @param  id_ref_a、iq_ref_a 为矢量限幅后的两轴参考，单位 A。
 * 输出    按电角速度和电机模型修正 Ud、Uq，单位 V。
 * @note   CUR_FF_ENABLE 关闭时不修改输出。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Cur_LimitVoltage()
 * @brief  限制总电压矢量并反算两轴积分修正
 * @param  voltage_limit_v 为母线配置电压除以 √3，单位 V。
 * 输出    原地更新 Ud、Uq、cur_umag。超限时按缩放前后的差值修正积分器。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_BiasReady()
 * @brief  检查 0x5C 校准是否有独立的编码器原始样本和同向有效观测
 * @return 1 表示可采样。外推、低速、试验扰动或近期重捕获均拒绝。
 ***********************************************************/
uint8_t Moto_BiasReady(void)
{
    const float rpm = g_enc.rpm * M0_Param.enc_dir;
    return (uint8_t)(M0_Param.State == moto_Start && M0_Param.smo_en && M0_Param.calib_ok &&
        M0_Param.cur_ang_src == CUR_ANG_ENC && Enc_IsHealthy() && !g_enc.missed &&
        (M0_Param.Mode == Current_Mode || M0_Param.Mode == Speed_Mode || M0_Param.Mode == Position_Mode) &&
        !M0_Param.cog_cal && !M0_Param.sweep_tick && !M0_Param.cog_test_ticks &&
        isfinite(SMO.theta_e) && isfinite(SMO.E_mag) && SMO.E_mag >= SL_AUTO_UP_E &&
        fabsf(rpm) >= SL_CLOSE_N_MIN && fabsf(rpm) <= SL_TARGET_MAX_RPM &&
        fabsf(SMO.n_rpm - rpm) <= 0.25f * fabsf(rpm) &&
        SMO.lock_quality >= 0.0f && SMO.lock_quality < SMO_REACQ_SIN_TH && !SMO.reacq_cnt);
}

/***********************************************************
 * 函数名  Cur_CollectBias()
 * @brief  用组 5 同拍原码电角计算观测偏置，跨 ±π 时仍按圆周均值处理
 * @note   每 100 ms 比较平均转速，漂移超过首窗 5% 或集中度不足 0.95 则舍弃整轮。
 *         失效不覆盖原值。43 采集中、44 拒绝或中断、45 成功，结果只保存在 RAM。
 ***********************************************************/
static void Cur_CollectBias(void)
{
    static float cos_sum, first_rpm, block_sum;
    static uint16_t block_ticks;
    const uint16_t block_n = MOTO_TICKS_MS(MOTO_CURRENT_HZ, 100u);
    const float rpm = g_enc.rpm * M0_Param.enc_dir;
    float error_rad;
    if (!Moto_BiasReady() || Vofa_ProtoStopPending()) { goto reject; }
    if (!M0_Param.smo_cal_cnt)
    {
        block_ticks = 0u;
        block_sum = cos_sum = M0_Param.smo_cal_sum = 0.0f;
        first_rpm = rpm;
    }
    if (fabsf(rpm - first_rpm) > 0.20f * fabsf(first_rpm)) { goto reject; }
    block_sum += rpm;
    if (++block_ticks == block_n)
    {
        const float mean = block_sum / (float)block_n;
        if (M0_Param.smo_cal_cnt < block_n) { first_rpm = mean; }
        if (fabsf(mean - first_rpm) > 0.05f * fabsf(first_rpm)) { goto reject; }
        block_ticks = 0u;
        block_sum = 0.0f;
    }
    error_rad = SMO.theta_e - Moto_EncTheta();
    if (!isfinite(error_rad)) { goto reject; }
    M0_Param.smo_cal_sum += _mysin(error_rad);
    cos_sum += _mycos(error_rad);
    if (++M0_Param.smo_cal_cnt < SMO_BIAS_TICKS) { return; }
    {
        const float sn = M0_Param.smo_cal_sum / (float)SMO_BIAS_TICKS;
        const float cs = cos_sum / (float)SMO_BIAS_TICKS;
        if (!(sn * sn + cs * cs >= 0.95f * 0.95f)) { goto reject; }
        M0_Param.smo_zero_off = atan2f(sn, cs);
    }
    VOFA_CalibResult = 45u;
    M0_Param.smo_cal_on = 0u;
    return;
reject:
    M0_Param.smo_cal_on = 0u;
    VOFA_CalibResult = 44u;
}

/***********************************************************
 * 函数名  Cur_UpdateObserver()
 * @brief  以先前电压与本拍电流推进滑模观测器
 * @param  dt_s 为电流周期，单位 s。
 * 输出    观测开启时更新 SMO 和下一拍使用的 αβ 电压缓存。
 * @note   有零偏请求时累加角差，达到 SMO_BIAS_TICKS 后更新偏置。
 ***********************************************************/
static void Cur_UpdateObserver(float dt_s)
{
    if (M0_Param.smo_en != 0u)
    {
        SMO_Update(s_prev_alpha_v, s_prev_beta_v,
                   M0_Param.Ialpha, M0_Param.Ibeta, dt_s);
        s_prev_alpha_v = M0_Param.Ualpha;
        s_prev_beta_v = M0_Param.Ubeta;

        if (M0_Param.smo_cal_on) { Cur_CollectBias(); }
    }
}

/***********************************************************
 * 函数名  Moto_Current_Loop()
 * @brief  执行一拍电流闭环并在输出有效时更新 PWM
 * @param  从 M0_Param 读取目标、母线配置和增益，从编码器与 ADC 取得反馈。
 * 输出    正常时更新 Ud、Uq、占空比及捕获数据，随后推进观测器。
 * @note   角度源为编码器时要求标定有效且反馈健康。数值异常走停机原因 8。
 ***********************************************************/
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

    /* 组 9 对照由 ADC 拍计时。模式、转速、组号或用户开关变化立即撤销临时覆盖。 */
    if (M0_Param.cog_test_ticks) {
        if (M0_Param.State != moto_Start || M0_Param.Mode != Speed_Mode ||
            M0_Param.vofa_grp != VOFA_GRP_COMPARE || !M0_Param.spd_en || M0_Param.ang_on ||
            M0_Param.cog_en || M0_Param.cog_cal || M0_Param.cur_ang_src != CUR_ANG_ENC ||
            M0_Param.spd_target_rpm != M0_Param.cog_test_rpm ||
            !(fabsf(g_enc.rpm*M0_Param.enc_dir-M0_Param.cog_test_rpm) < 50.0f))
            M0_Param.cog_test_ticks = 0u;
        else --M0_Param.cog_test_ticks;
    }
    Cur_RampReference(step_a);
    Cur_UpdateCogging();
    id_ref_a = s_id_ramp_a;
    iq_ref_a = s_iq_ramp_a;
    /* 阻尼只处理给定分量。随后叠加齿槽电流，避免给标定表引入额外相位滞后。 */
    Cur_ApplyDamping(&id_ref_a, &iq_ref_a);
    iq_ref_a += M0_Param.cog_comp;
    if (!isfinite(id_ref_a) || !isfinite(iq_ref_a)) {
        Moto_StopInvalidFeedback();
        return;
    }
    Cur_LimitReference(&id_ref_a, &iq_ref_a);
    g_sl_id_ref_a = id_ref_a;
    M0_Param.iq_applied_ref = iq_ref_a;

    /* 两轴共享增益但分别保存积分电压。这里的 cur_ki 已乘过电流周期。 */
    M0_Param.Ud = Cur_PI(id_ref_a, M0_Param.Id, M0_Param.cur_kp, M0_Param.cur_ki,
                         &M0_Param.cur_i_d, voltage_limit_v);
    M0_Param.Uq = Cur_PI(iq_ref_a, M0_Param.Iq,
                         M0_Param.cur_kp, M0_Param.cur_ki, &M0_Param.cur_i_q, voltage_limit_v);
    /* 单轴 PI 限幅无法约束合成矢量。前馈也会占用母线电压裕量，故在叠加后再限幅。 */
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

/***********************************************************
 * 函数名  Moto_CurrentOffsetReady()
 * @brief  检查采样链和电流零偏是否都已就绪
 * @return 两者同时有效返回 1，否则返回 0。
 * @note   与编码器电角度标定标志 calib_ok 分开判断。
 ***********************************************************/
uint8_t Moto_CurrentOffsetReady(void)
{
    return (uint8_t)((s_offset_ready != 0u) && (Moto_SamplingReady() != 0u));
}

/***********************************************************
 * 函数名  OffsetInRange()
 * @brief  检查零点两侧的 ADC 余量能否覆盖设定电流
 * @param  offset 为平均零偏原码，gain 为该相增益修正系数。
 * @return 两侧都能覆盖 CUR_TGT_MAX_A 时返回 1，否则返回 0。
 ***********************************************************/
static uint8_t OffsetInRange(float offset, float gain)
{
    float margin = CUR_TGT_MAX_A / (ADCi_2_A * gain);
    return (uint8_t)((offset >= margin) && (offset <= ADC_MaxVal - margin));
}

/***********************************************************
 * 函数名  Moto_Current_Offset_Calib()
 * @brief  在零偏校准状态处理一拍 ADC 原始值
 * 输出    窗口完整且各相合格才发布零偏。成功以原因 6 停机，异常以原因 9 停机。
 * @note   默认 500 拍。Board3 只校准 A、B 两相，C 相由两相电流重构。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_InvalidateCurrentOffset()
 * @brief  撤销旧零偏的可用标志并清空累加窗口
 * 输出    清零计数及各相累加器，保留上次发布的码值供诊断。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Moto_Calib_Restart()
 * @brief  在满足条件时启动新一轮电流零偏校准
 * 输出    先清空旧窗口，再切换到 moto_Calib。
 * @note   非停机、采样链未就绪或已有停止请求时直接返回。
 ***********************************************************/
void Moto_Calib_Restart(void)
{
    if ((M0_Param.State != moto_Stop) || (Moto_SamplingReady() == 0u) ||
        (Vofa_ProtoStopPending() != 0u)) { return; }
    Moto_InvalidateCurrentOffset();
    Moto_Set_State(moto_Calib);
}
