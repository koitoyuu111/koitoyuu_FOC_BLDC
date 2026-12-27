/*============================================================================
 * 文件    moto_mit.inc    有感 MIT 阻抗外环，由 Moto_Task.c 包含
 * 入口    Moto_Mit_Loop()
 * 信号路径  机械角与测速 → 弹簧力矩、阻尼力矩、前馈力矩 → 限幅 Iq → 原电流环
 * 计时    仅按 ADC 拍计数，不依赖 USB 心跳或主循环。
 ============================================================================*/
#include <math.h>

/***********************************************************
 * 函数名  Moto_Mit_Loop()
 * @brief  计算一拍机械轴阻抗给定，并执行有感电流闭环。
 * 输入    上一拍编码器角度和转速，主循环整组发布的五个参数及 Kt。
 * 输出    Id 设为零，Iq 单位 A。仅在有效的试验窗口内产生非零目标。
 * @note   原点锁定在使能位置。行程保护小于半圈，跨编码器零位时取最短差。
 *         电流环负责更新下一拍编码器样本，保留原有参考斜坡和反馈保护。
 ***********************************************************/
static void Moto_Mit_Loop(void)
{
    MotoMitState *mit = &M0_Param.mit;
    float delta_rad = Enc_MechRadDir(M0_Param.enc_dir) - mit->origin_rad;
    const float speed_rad_s = g_enc.rpm * M0_Param.enc_dir * 0.104719755f;
    const float limit_a = M0_Param.spd_iq_max;
    float torque_nm = 0.0f;

    if (delta_rad > 3.14159265f) { delta_rad -= 6.28318531f; }
    if (delta_rad < -3.14159265f) { delta_rad += 6.28318531f; }
    if ((mit->phase != MIT_WAIT && mit->phase != MIT_ACTIVE) ||
        M0_Param.vofa_grp != VOFA_GRP_MIT || M0_Param.cur_ang_src != CUR_ANG_ENC ||
        !M0_Param.calib_ok || !Enc_IsHealthy() || !isfinite(delta_rad) ||
        !isfinite(speed_rad_s) || fabsf(delta_rad) > 1.2f || fabsf(speed_rad_s) > 15.0f ||
        !isfinite(limit_a) || limit_a <= 0.0f || !(mit->kt >= 0.001f && mit->kt <= 5.0f))
    {
        goto fault;
    }
    mit->position_rad = delta_rad;
    mit->speed_rad_s = speed_rad_s;
    if (mit->ticks_left == 0u)
    {
        mit->phase = MIT_EXPIRED;
        g_stop_reason = 15u;
        Moto_Set_State(moto_Stop);
        return;
    }
    --mit->ticks_left;
    if (mit->phase == MIT_ACTIVE)
    {
        torque_nm = mit->kp * (mit->target_rad - delta_rad) +
                    mit->kd * (mit->target_rad_s - speed_rad_s) + mit->ff_nm;
        if (!isfinite(torque_nm)) { goto fault; }
    }
    mit->request_nm = torque_nm;
    M0_Param.Id_tgt = 0.0f;
    /* 限制目标电流，不把估算力矩当作实际轴端力矩。 */
    const float max_a = limit_a < MIT_MAX_A ? limit_a : MIT_MAX_A;
    M0_Param.Iq_tgt = _myClamp(torque_nm / mit->kt, -max_a, max_a);
    Moto_Current_Loop();
    return;

fault:
    mit->phase = MIT_FAULT;
    g_stop_reason = 16u;
    Moto_Set_State(moto_Stop);
}
