/* 位置环

  组成：Moto_Position_Loop（梯形速度规划 + 位置 P + 速度 PI + 电流环）。
  依赖：位置外环在速度拍上再分频，见下面的 POS_DIV_OF_SPD。
 */

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/* ---- 位置外环的两级分频 ----
 * 位置外环 1 kHz = 10 kHz 速度内环 ÷ 10。s_pos_div 数的是【速度拍】，
 * 所以判据必须用 POS_LOOP_DIV / SPD_LOOP_DIV，不能直接比 POS_LOOP_DIV
 * （那会变成 40 个原始拍 = 2 ms = 500 Hz）。
 * ⚠ 要求 POS_LOOP_DIV 是 SPD_LOOP_DIV 的整数倍。 */
#if (POS_LOOP_DIV % SPD_LOOP_DIV) != 0
#error "POS_LOOP_DIV 必须是 SPD_LOOP_DIV 的整数倍（位置环在速度拍上再分频）"
#endif
#define POS_DIV_OF_SPD      ((uint8_t)(POS_LOOP_DIV / SPD_LOOP_DIV))

static uint8_t s_pos_div = 0u;      /* 位置外环分频（数速度拍） */

static float s_pos_v = 0.0f;         /* 当前轨迹速度 rad/s */

void Moto_Position_Reset(void)
{
    s_pos_div = 0u;
    s_pos_v = 0.0f;
}

void Moto_Position_Loop(void)
{
    uint8_t do_speed;
    uint8_t do_pos;

    /* 两级分频：位置外环 1 kHz、速度内环恢复 **10 kHz** */
    do_pos   = 0u;
    do_speed = (uint8_t)((++g_spd_div >= SPD_LOOP_DIV) ? 1u : 0u);
    if (do_speed != 0u)
    {
        g_spd_div = 0u;
        /* 位置外环：在【速度拍】上再分频。
         * ⚠ s_pos_div 数的是"速度拍"，不是原始拍 —— 所以判据是
         * POS_LOOP_DIV/SPD_LOOP_DIV（20/2 = 10 个速度拍 = 20 个原始拍 = 1 ms），
         * 不能直接比 POS_LOOP_DIV（那样会变成 40 个原始拍 = 2 ms = 500 Hz）。 */
        if (++s_pos_div >= POS_DIV_OF_SPD) { s_pos_div = 0u; do_pos = 1u; }
    }

    if (do_speed == 0u)
    {
        Moto_Current_Loop();              /* 中间拍：只跑内环 */
        return;
    }

    if (do_pos != 0u)
    {
        /* ============ 位置外环（1 kHz，Ts_pos = Ts × POS_LOOP_DIV = 1 ms）============ */
        const float Ts_pos = M0_Param.Ts * (float)POS_LOOP_DIV;
        /*不再直接用 enc_raw —— 改走【剔野值 + 一阶低通】的机械角。
         * raw 角喂进 P=480 的位置环会被放大成满幅速度指令。详见上面那个函数。 */
        const float a_meas = Enc_MechFiltered(Ts_pos, M0_Param.enc_dir);
        float d;
        float ang_e;
        float spd_ref;

        /* ① pos_ref 沿【梯形速度曲线】爬向 pos_tgt（改） */
        {
            const float acc_rad = (M0_Param.pos_acc / 60.0f) * _2PI;      /* rad/s² */
            const float v_max   = (M0_Param.pos_vmax / 60.0f) * _2PI;  /* rad/s  */
            float v_allow;      /* 刹车曲线允许的速度 */
            float v_tgt;        /* 本拍期望速度     */
            float dv;           /* 本拍允许的速度增量 */
            float dist;

            d = M0_Param.pos_tgt - M0_Param.pos_ref;
            d = foc_wrap_pi(d);                             /* 目标差按最短路径 */
            dist = fabsf(d);

            /* 刹车曲线：v = √(2·a·dist)。dist = 0 时严格为 0，不会漏过目标 */
            v_allow = sqrtf(2.0f * acc_rad * dist);
            v_tgt   = (v_allow < v_max) ? v_allow : v_max;

            /* 斜率受限（dv = a·Ts）：起步和换向都不冲击 */
            dv = acc_rad * Ts_pos;
            if (s_pos_v < v_tgt)
            {
                s_pos_v += dv;
                if (s_pos_v > v_tgt) { s_pos_v = v_tgt; }
            }
            else if (s_pos_v > v_tgt)
            {
                s_pos_v -= dv;
                if (s_pos_v < v_tgt) { s_pos_v = v_tgt; }
            }

            /* 硬保证不超刹车曲线 —— 防 s_pos_v 陈旧（切模式前残留），
             * 或 pos_vmax / POS_ACC_RPM_S 在线改大导致冲过头。 */
            if (s_pos_v > v_allow) { s_pos_v = v_allow; }
            if (s_pos_v < 0.0f)    { s_pos_v = 0.0f; }

            if (dist <= (s_pos_v * Ts_pos))
            {
                M0_Param.pos_ref = M0_Param.pos_tgt;    /* 到点：直接落位并停车 */
                s_pos_v = 0.0f;
            }
            else
            {
                const float step = s_pos_v * Ts_pos;
                M0_Param.pos_ref += (d > 0.0f) ? step : -step;
            }

            if (M0_Param.pos_ref >= _2PI) { M0_Param.pos_ref -= _2PI; }
            if (M0_Param.pos_ref <  0.0f) { M0_Param.pos_ref += _2PI; }
        }

        /* ② 误差 = pos_ref − 实测角，卷 ±π */
        ang_e = M0_Param.pos_ref - a_meas;
        ang_e = foc_wrap_pi(ang_e);

        /* ③ P → 速度目标，钳 ±pos_vmax */
        spd_ref = M0_Param.pos_kp * ang_e;
        if (spd_ref >  M0_Param.pos_vmax) { spd_ref =  M0_Param.pos_vmax; }
        if (spd_ref < -M0_Param.pos_vmax) { spd_ref = -M0_Param.pos_vmax; }

        M0_Param.pos_err = ang_e;
        M0_Param.ang_tgt = M0_Param.pos_ref;    /* ang_tgt 同步，通道兼容 */
        M0_Param.ang_on  = 1u;
        M0_Param.spd_ref = spd_ref;             /* 交给速度内环保持，下面 10 kHz 沿用 */
    }

    /* ============ 速度内环（10 kHz）============
     * 非位置拍传 M0_Param.spd_ref 自己 → 沿用上一次位置环算出的目标。 */
    Moto_Speed_PI(M0_Param.spd_ref);
}
