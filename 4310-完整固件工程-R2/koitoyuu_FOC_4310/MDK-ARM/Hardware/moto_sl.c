/*============================================================================
 * 文件    moto_sl.c    I/F 强拖与 SMO 无感速度闭环
 * 入口    Moto_SL_Speed_Loop()，IF_Mode 和 SL_Speed_Mode 每个 ADC 周期共用一次
 * 单位    转速为机械 rpm，角度为电角 rad，反电势为 V，电流为 A。
 *
 * 函数索引
 *   Sl_ClearWindow()                 清除当前方向的判定样本
 *   Moto_SL_Reset()                  清理本次运行的交接状态
 *   Sl_CanEngage()                   检查手动、自动切入的公共条件
 *   Moto_SL_Engage()                 保持换相角与电流 PI，交接给速度环
 *   Sl_Remaining()                    计算平滑交接的剩余比例
 *   Sl_Advance()                      更新相位、旋转电流历史并检查退出条件
 *   Moto_SL_Reference()               将转子系参考转回实际换相坐标
 *   Moto_SL_Stage()                   编码组 13 的运行阶段
 *   Moto_SL_TorqueCurrent()           将实测电流投影到观测转子 q 轴
 *   Sl_ReturnToIF()                  正常降速时按观测角与速度续接强拖
 *   Sl_WindowReady()                 统计一个完整确认窗口
 *   Sl_LossReason()                  识别反电势不足、测速偏差和频繁重捕获
 *   Sl_RunSpeedPI()                  按速度环周期更新给定和 PI
 *   Moto_SL_Speed_Loop()             每拍选择一条控制路径或保护停机
 ============================================================================*/
#include "Moto_Task.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

static uint16_t s_window_ticks;
static uint16_t s_valid_ticks;
static uint16_t s_loss_ticks;
typedef struct {
    uint16_t age, valid, low;       /* 进入时长、连续确认及非指令掉速计数，单位 ADC 拍 */
    uint8_t active;
    float offset_rad;               /* 初始观测角减强拖角，带符号 */
    float direct_a, excess_a;       /* 转子系初始 d 轴和超出速度积分预置的 q 轴参考 */
} Sl_Handoff_t;
static Sl_Handoff_t s_handoff;
static float    s_speed_error_rpm;
float g_sl_auto_dbg = -1.0f;     /* 组 5 CH11，当前方向窗口满足率，−1 表示未统计。 */

/***********************************************************
 * 函数名  Sl_ClearWindow()
 * @brief  丢弃上一次采样窗口，禁止切入和退出共用历史
 ***********************************************************/
static void Sl_ClearWindow(void)
{
    s_window_ticks = 0u;
    s_valid_ticks = 0u;
    g_sl_auto_dbg = -1.0f;
}

/***********************************************************
 * 函数名  Moto_SL_Reset()
 * @brief  清理无感交接状态和速度环历史
 * @note   停机、切入和正常退回时调用。保留指令和电流 PI，由调用处决定去向。
 ***********************************************************/
void Moto_SL_Reset(void)
{
    Sl_ClearWindow();
    s_handoff = (Sl_Handoff_t){0};
    s_loss_ticks = 0u;
    s_speed_error_rpm = 0.0f;
    g_sl_align_off = 0.0f;
    g_sl_spd_ref = 0.0f;
    g_sl_settle = 0u;
    g_spd_div = 0u;
    M0_Param.spd_integ = 0.0f;
}

/***********************************************************
 * 函数名  Sl_CanEngage()
 * @brief  检查 I/F 运行阶段、观测有效性和转向
 * @return 强拖角速度、目标与观测同向且均已脱离低速区时返回 1。
 * @note   手动切入也不能跳过对齐、反转限制和重捕获检查。
 ***********************************************************/
static uint8_t Sl_CanEngage(void)
{
    const float rpm = SMO.n_rpm;
    const float target_rpm = M0_Param.if_target_rpm;
    const float open_rad_s = M0_Param.ol_w;
    const float min_rad_s = SL_CLOSE_N_MIN * (_2PI / 60.0f) * M0_Param.Pole;

    return (uint8_t)(M0_Param.State == moto_Start &&
        (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode) &&
        M0_Param.cur_ang_src == CUR_ANG_OL && M0_Param.ol_stage != OL_ALIGN &&
        M0_Param.smo_en && !M0_Param.smo_cal_on &&
        isfinite(rpm) && isfinite(target_rpm) && isfinite(open_rad_s) &&
        isfinite(SMO.E_mag) && isfinite(SMO.theta_e) && isfinite(SMO.omega_e) &&
        isfinite(M0_Param.w) && isfinite(M0_Param.wt) && isfinite(M0_Param.smo_zero_off) &&
        isfinite(M0_Param.Id) && isfinite(M0_Param.Iq) &&
        isfinite(g_sl_id_ref_a) && isfinite(M0_Param.iq_applied_ref) &&
        isfinite(M0_Param.spd_iq_max) && M0_Param.spd_iq_max > 0.0f &&
        fabsf(rpm) > SL_CLOSE_N_MIN && fabsf(target_rpm) > SL_CLOSE_N_MIN &&
        min_rad_s > 0.0f && fabsf(open_rad_s) > min_rad_s &&
        (SL_REV_ENGAGE_EN || rpm > 0.0f) &&
        ((rpm > 0.0f) == (target_rpm > 0.0f)) && ((rpm > 0.0f) == (open_rad_s > 0.0f)) &&
        SMO.E_mag > SL_CLOSE_E_MIN && SMO.reacq_cnt < SL_LOST_REACQ &&
        SMO.lock_quality >= 0.0f && SMO.lock_quality < SMO_REACQ_SIN_TH);
}

/***********************************************************
 * 函数名  Moto_SL_Engage()
 * @brief  在同一次使能内完成 I/F 到 SMO 的交接
 * @return 成功返回 1。拒绝时不改变角度源、目标和积分。
 * @note   ADC 中断或 0x67 命令临界区调用。通用切模式流程会停机并清电流环，
 *         此处仅改变外环和角度源。首拍扣除对齐差，后续由电流环逐步释放。
 ***********************************************************/
uint8_t Moto_SL_Engage(void)
{
    float sn, cs, limit_a, hold_a, rotor_q_a;
    if (!Sl_CanEngage() || Vofa_ProtoStopPending()) { return 0u; }

    Moto_SL_Reset();
    g_sl_align_off = foc_wrap_pi(SMO.theta_e - M0_Param.smo_zero_off - M0_Param.wt);
    sn = _mysin(g_sl_align_off);
    cs = _mycos(g_sl_align_off);
    limit_a = fminf(M0_Param.spd_iq_max, SL_SPD_IQ_MAX_A);
    /* I/F 的 q 轴未必是转矩轴。按实测转子系电流预置积分，首拍速度误差为零。
     * 交接前已限幅的参考单独投影，保留原电流矢量，转矩分量始终服从用户限幅。 */
    hold_a = fminf(limit_a, SL_IQ_HOLD_MAX_A);
    hold_a = _myClamp(cs * M0_Param.Iq - sn * M0_Param.Id, -hold_a, hold_a);
    rotor_q_a = cs * M0_Param.iq_applied_ref - sn * g_sl_id_ref_a;
    s_handoff.active = 1u;
    s_handoff.offset_rad = g_sl_align_off;
    s_handoff.direct_a = cs * g_sl_id_ref_a + sn * M0_Param.iq_applied_ref;
    s_handoff.excess_a = _myClamp(rotor_q_a, -limit_a, limit_a) - hold_a;
#if CUR_FF_ENABLE
    /* 首拍速度来源也会变。以旧前馈减新前馈补入积分，避免转速差造成反电势阶跃。 */
    {
        const float dw = M0_Param.w - SMO.omega_e;
        M0_Param.cur_i_d -= CUR_FF_DECOUPLE_SIGN * dw * M0_Param.Ls * M0_Param.iq_applied_ref;
        M0_Param.cur_i_q += dw * (M0_Param.Ls * g_sl_id_ref_a + MOTOR_PSI_F);
    }
#endif
    g_sl_spd_ref = SMO.n_rpm;
    g_sl_settle = SL_SETTLE_N;
    M0_Param.spd_target_rpm = M0_Param.if_target_rpm;
    M0_Param.spd_integ = hold_a;
    M0_Param.Id_tgt = 0.0f;
    M0_Param.Iq_tgt = hold_a;
    M0_Param.Mode = SL_Speed_Mode;
    M0_Param.cur_ang_src = CUR_ANG_SMO;
    VOFA_CalibResult = 30u;
    return 1u;
}

/***********************************************************
 * 函数名  Sl_Remaining()
 * @brief  三次曲线从 1 平滑降到 0，两个端点斜率均为零
 * @param  ticks 为交接时长，单位 ADC 拍。
 ***********************************************************/
static float Sl_Remaining(uint16_t ticks)
{
    const float x = (float)s_handoff.age / (float)ticks;
    return x >= 1.0f ? 0.0f : (1.0f - x) * (1.0f - x) * (1.0f + 2.0f * x);
}

/***********************************************************
 * 函数名  Moto_SL_Reference()
 * @brief  将 d 轴渐退分量和速度 PI 转矩指令投回本拍 Park 坐标
 * @param  id_a、iq_a 输入为转子系参考，输出为实际换相坐标系参考，单位 A。
 * @note   转矩过渡期间仍保留速度 PI 的即时调节，交接结束后完全旁路。
 ***********************************************************/
void Moto_SL_Reference(float *id_a, float *iq_a)
{
    if (s_handoff.active)
    {
        const float sn = _mysin(g_sl_align_off);
        const float cs = _mycos(g_sl_align_off);
        const float limit_a = fminf(M0_Param.spd_iq_max, SL_SPD_IQ_MAX_A);
        const float d = s_handoff.direct_a * Sl_Remaining(SL_BLEND_N);
        const float q = _myClamp(*iq_a + s_handoff.excess_a * Sl_Remaining(SL_TORQUE_N),
                                 -limit_a, limit_a);
        *id_a = cs * d - sn * q;
        *iq_a = sn * d + cs * q;
    }
}

/***********************************************************
 * 函数名  Sl_Advance()
 * @brief  逐拍更新交接角并检查有界退出条件
 * @param  good 表示本拍未触发失锁条件。返回 0 表示交接确认超时。
 ***********************************************************/
static uint8_t Sl_Advance(uint8_t good)
{
    if (s_handoff.active)
    {
        const float old_rad = g_sl_align_off;
        ++s_handoff.age;
        g_sl_align_off = s_handoff.offset_rad * Sl_Remaining(SL_BLEND_N);
        if (old_rad != g_sl_align_off) { Moto_Current_Rotate(old_rad - g_sl_align_off); }
        if (good && fabsf(SMO.n_rpm) > SL_AUTO_DN_RPM && SMO.E_mag > SL_CLOSE_E_MIN &&
            SMO.lock_quality >= 0.0f && SMO.lock_quality < SMO_REACQ_SIN_TH &&
            ((SMO.n_rpm > 0.0f) == (g_sl_spd_ref > 0.0f)))
        {
            ++s_handoff.valid;
        }
        else { s_handoff.valid = 0u; }
        if (s_handoff.age >= SL_BLEND_N && s_handoff.valid >= SL_TRACK_N)
        {
            s_handoff.active = 0u;
        }
        else if (s_handoff.age >= SL_TIMEOUT_N) { return 0u; }
    }
    return 1u;
}

/***********************************************************
 * 函数名  Moto_SL_Stage()
 * @brief  组 13 区分静止、强拖、矢量交接和已确认闭环
 * @return 60 非运行，61 对齐，62 变速，63 恒频，64 交接，65 闭环，66 反馈保护。
 ***********************************************************/
uint8_t Moto_SL_Stage(void)
{
    if (M0_Param.Mode != IF_Mode && M0_Param.Mode != SL_Speed_Mode) { return 60u; }
    if (M0_Param.State != moto_Start) { return g_stop_reason == 8u ? 66u : 60u; }
    if (M0_Param.cur_ang_src == CUR_ANG_SMO) { return s_handoff.active ? 64u : 65u; }
    if (M0_Param.ol_stage == OL_ALIGN) { return 61u; }
    return fabsf(M0_Param.ol_w - M0_Param.if_target_rpm * (_2PI / 60.0f) * M0_Param.Pole)
           > 0.1f ? 62u : 63u;
}

/***********************************************************
 * 函数名  Moto_SL_TorqueCurrent()
 * @brief  投影同拍反馈到观测转子 q 轴，单位 A，仅供诊断
 * @note   强拖期角度尚未锁定时只作参考，不能视为轴端力矩实测值。
 ***********************************************************/
float Moto_SL_TorqueCurrent(void)
{
    const float angle = M0_Param.cur_ang_src == CUR_ANG_SMO ? g_sl_align_off :
                        foc_wrap_pi(SMO.theta_e - M0_Param.smo_zero_off - M0_Param.wt);
    return M0_Param.Iq * _mycos(angle) - M0_Param.Id * _mysin(angle);
}

/***********************************************************
 * 函数名  Sl_ReturnToIF()
 * @brief  正常降速时由最近一次实际换相角继续积分
 * 输出    保留用户的有符号目标，包括零速。跳过静止对齐，不重复推进角度。
 ***********************************************************/
static void Sl_ReturnToIF(void)
{
    M0_Param.ol_theta = M0_Param.wt;
    M0_Param.ol_w = SMO.n_rpm * (_2PI / 60.0f) * M0_Param.Pole;
    M0_Param.ol_stage = OL_RUN;
    M0_Param.cur_ang_src = CUR_ANG_OL;
    M0_Param.spd_target_rpm = 0.0f;
    Moto_SL_Reset();
    VOFA_CalibResult = 39u;
}

/***********************************************************
 * 函数名  Sl_WindowReady()
 * @brief  每个 ADC 周期累计一个样本，满窗后按整数比例比较
 * @param  closing 为 1 统计升速切入，为 0 统计降速退出。valid 表示本拍达标。
 * @return 整窗达标且当前拍仍满足条件时返回 1。
 ***********************************************************/
static uint8_t Sl_WindowReady(uint8_t closing, uint8_t valid)
{
    const uint16_t ticks = closing ? SL_AUTO_UP_N : SL_AUTO_DN_N;
    const uint16_t pct = closing ? SL_AUTO_UP_PCT : SL_AUTO_DN_PCT;
    uint8_t ready;

    if (!M0_Param.sl_auto_en || !M0_Param.smo_en || M0_Param.ol_stage == OL_ALIGN)
    {
        Sl_ClearWindow();
        return 0u;
    }
    ++s_window_ticks;
    if (valid) { ++s_valid_ticks; }
    g_sl_auto_dbg = 100.0f * (float)s_valid_ticks / (float)s_window_ticks;
    if (s_window_ticks < ticks) { return 0u; }

    ready = (uint8_t)(valid && 100u * (uint32_t)s_valid_ticks >= (uint32_t)ticks * pct);
    s_window_ticks = 0u;
    s_valid_ticks = 0u;
    return ready;
}

/***********************************************************
 * 函数名  Sl_LossReason()
 * @brief  合并本拍失锁条件，供降速交接和连续失锁保护共用
 * @return 位 0 反电势低，位 1 编码器测速差过大，位 2 重捕获频繁。
 * @note   交接初期只暂缓可选编码器比对，低反电势和重捕获仍参与保护。
 ***********************************************************/
static uint8_t Sl_LossReason(void)
{
    uint8_t reason = 0u;
    if (SMO.E_mag < SL_LOST_E_V) { reason |= 1u; }
    if (SMO.reacq_cnt >= SL_LOST_REACQ) { reason |= 4u; }
    if (g_sl_settle > 0u) { --g_sl_settle; }
    if (SL_ENC_XCHECK_EN && g_enc.en && Enc_IsHealthy())
    {
        const float error_rpm = SMO.n_rpm - g_enc.rpm * M0_Param.enc_dir;
        s_speed_error_rpm += SL_DN_LPF_K * (error_rpm - s_speed_error_rpm);
        if (!g_sl_settle && fabsf(s_speed_error_rpm) > SL_LOST_DN_RPM) { reason |= 2u; }
    }
    else
    {
        s_speed_error_rpm = 0.0f;
    }
    return reason;
}

/***********************************************************
 * 函数名  Sl_RunSpeedPI()
 * @brief  按速度分频更新给定，非分频拍只运行电流环
 * @note   Moto_Speed_PI() 内部已调用一次电流环。给定斜率单位为机械 rpm/s。
 ***********************************************************/
static void Sl_RunSpeedPI(void)
{
    const float target_rpm = M0_Param.spd_target_rpm;
    if (++g_spd_div < SPD_LOOP_DIV)
    {
        Moto_Current_Loop();
        return;
    }
    g_spd_div = 0u;
#if IF_RAMP_BYPASS_SL
    g_sl_spd_ref = target_rpm;
#else
    {
        const float step_rpm = SL_SPD_SLEW_RPM_S * M0_Param.Ts * (float)SPD_LOOP_DIV;
        g_sl_spd_ref += _myClamp(target_rpm - g_sl_spd_ref, -step_rpm, step_rpm);
    }
#endif
    Moto_Speed_PI(g_sl_spd_ref);
}

/***********************************************************
 * 函数名  Moto_SL_Speed_Loop()
 * @brief  每拍先检查当前角度源，再执行一次 I/F、电流或速度控制
 * 输出    正常降速可续接强拖。观测异常停机，须重新使能，禁止自动施加强拖电流。
 ***********************************************************/
void Moto_SL_Speed_Loop(void)
{
    uint8_t reason;
    if (M0_Param.cur_ang_src == CUR_ANG_OL)
    {
        const uint8_t valid = (uint8_t)(fabsf(SMO.n_rpm) >= SL_AUTO_UP_RPM &&
            SMO.E_mag >= SL_AUTO_UP_E && Sl_CanEngage());
        if (Sl_WindowReady(1u, valid) && Moto_SL_Engage())
        {
            Moto_Current_Loop();
            return;
        }
        Moto_IF_Loop();
        return;
    }

    if (M0_Param.cur_ang_src != CUR_ANG_SMO || !M0_Param.smo_en ||
        !isfinite(SMO.E_mag) || !isfinite(SMO.n_rpm) || !isfinite(SMO.omega_e) ||
        !isfinite(SMO.theta_e) || !isfinite(M0_Param.spd_target_rpm))
    {
        Moto_StopInvalidFeedback();
        return;
    }

    reason = Sl_LossReason();
    if (reason)
    {
        if (++s_loss_ticks >= SL_LOST_N)
        {
            VOFA_CalibResult = (uint8_t)(32u + reason);
            Moto_StopInvalidFeedback();
            return;
        }
    }
    else
    {
        s_loss_ticks = 0u;
    }

    /* 只有主动降速或换向才允许自动回拖。高目标下持续低速或反向按异常停机，
     * 不反复注入 I/F 电流。低反电势和重捕获保护始终在前面独立计时。 */
    const uint8_t down = (uint8_t)(fabsf(M0_Param.spd_target_rpm) <= SL_AUTO_DN_RPM ||
        M0_Param.spd_target_rpm * g_sl_spd_ref < 0.0f);
    if (!down && SMO.n_rpm * (M0_Param.spd_target_rpm > 0.0f ? 1.0f : -1.0f) <= SL_AUTO_DN_RPM)
    {
        if (++s_handoff.low >= SL_AUTO_DN_N)
        {
            VOFA_CalibResult = 40u;
            Moto_StopInvalidFeedback();
            return;
        }
    }
    else { s_handoff.low = 0u; }
    if (Sl_WindowReady(0u, (uint8_t)(down && !reason && fabsf(SMO.n_rpm) <= SL_AUTO_DN_RPM)))
    {
        Sl_ReturnToIF();
        Moto_IF_Loop();
        return;
    }
    if (!Sl_Advance((uint8_t)!reason))
    {
        VOFA_CalibResult = 41u;
        Moto_StopInvalidFeedback();
        return;
    }
    Sl_RunSpeedPI();
}
