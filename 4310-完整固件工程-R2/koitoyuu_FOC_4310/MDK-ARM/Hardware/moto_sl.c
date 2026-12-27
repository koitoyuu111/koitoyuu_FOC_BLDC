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
        isfinite(M0_Param.wt) && isfinite(M0_Param.smo_zero_off) &&
        isfinite(M0_Param.Iq) && isfinite(M0_Param.spd_iq_max) && M0_Param.spd_iq_max > 0.0f &&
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
    float limit_a;
    float hold_a;
    if (!Sl_CanEngage() || Vofa_ProtoStopPending()) { return 0u; }

    limit_a = M0_Param.spd_iq_max;
    if (limit_a > SL_IQ_HOLD_MAX_A) { limit_a = SL_IQ_HOLD_MAX_A; }
    hold_a = _myClamp(M0_Param.Iq, -limit_a, limit_a);
    Moto_SL_Reset();
    g_sl_align_off = foc_wrap_pi(SMO.theta_e - M0_Param.smo_zero_off - M0_Param.wt);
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

    if (Sl_WindowReady(0u, (uint8_t)(!reason && fabsf(SMO.n_rpm) <= SL_AUTO_DN_RPM)))
    {
        Sl_ReturnToIF();
        Moto_IF_Loop();
        return;
    }
    Sl_RunSpeedPI();
}
