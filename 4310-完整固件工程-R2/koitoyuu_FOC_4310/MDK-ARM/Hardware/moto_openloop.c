/*============================================================================
 * 文件    moto_openloop.c    V/F 开环与 I/F 强拖
 * 入口    Moto_Open_Loop()
 * V/F 直接生成电压，I/F 使用开环换相角并复用电流环。
 *
 * 函数索引
 *   Moto_OpenLoop_Reset()            复位开环阶段、角度、速度和计时
 *   Moto_OpenLoop_Stage()            在对齐、升频与运行阶段间推进
 *   Moto_OpenLoop_VF()               根据电频率幅值计算开环输出电压
 *   Moto_OpenLoop_Angle()            积分开环电角速度并处理整圈回绕
 *   Moto_Open_Loop()                 执行一拍 V/F 开环控制
 *   Moto_IF_Loop()                   按 I/F 目标方向选择转矩电流并调用内环
 ============================================================================*/

#include "Moto_Task.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/***********************************************************
 * 函数名  Moto_OpenLoop_Reset()
 * @brief  复位开环阶段、角度、速度和计时
 * 输出    回到 OL_ALIGN 并清除两轴电压。
 ***********************************************************/
void Moto_OpenLoop_Reset(void)
{
    M0_Param.ol_stage = OL_ALIGN;
    M0_Param.ol_theta = 0.0f;
    M0_Param.ol_w     = 0.0f;
    M0_Param.ol_t     = 0.0f;
    M0_Param.Ud = 0.0f;
    M0_Param.Uq = 0.0f;

    /* 编码器由 ADC 中断连续更新，主循环不得打断 DMA 读数。 */
    M0_Param.n_cmd_rpm = 0.0f;
}

/***********************************************************
 * 函数名  Moto_OpenLoop_Stage()
 * @brief  在对齐、升频与运行阶段间推进
 * @param  w_target 为目标电角速度（rad/s），dw_step 为每拍允许变化量。
 * 输出    更新 ol_stage 和 ol_w。对齐期间产生固定 d 轴电压。
 ***********************************************************/
void Moto_OpenLoop_Stage(const float w_target, const float dw_step)
{
    uint8_t reached = 0u;               /* 本拍是否已爬到目标速度 */

    switch (M0_Param.ol_stage)
    {
        case OL_ALIGN:
            /* d 轴灌直流，θ 固定在 0（sin(0)=0, cos(0)=1） */
            M0_Param.ol_w     = 0.0f;
            M0_Param.ol_theta = 0.0f;
            /* 对齐电压由"对齐电流 × 相电阻"算出来 —— 改 Rs 或对齐电流都自动跟随 */
            M0_Param.Ud       = M0_Param.ol_align_i_a * M0_Param.Rs;
            M0_Param.Uq       = 0.0f;

            if (M0_Param.ol_t >= OL_Align_S)
            {
                M0_Param.ol_t     = 0.0f;
                M0_Param.ol_stage = OL_RAMP;        /* 对齐够久了，转升频 */
            }
            /* 静态对齐仅用于起步，零点由匀速期间的 Calib_ThetaAccum 累计。 */
            break;

        case OL_RAMP:
        case OL_RUN:
        default:
            /* 不管目标怎么变，电角速度都【按斜率】爬过去 —— 升、降都要。 */
            if (M0_Param.ol_w < w_target)
            {
                M0_Param.ol_w += dw_step;
                if (M0_Param.ol_w >= w_target)
                {
                    M0_Param.ol_w = w_target;
                    reached = 1u;
                }
            }
            else if (M0_Param.ol_w > w_target)
            {
                M0_Param.ol_w -= dw_step;
                if (M0_Param.ol_w <= w_target)
                {
                    M0_Param.ol_w = w_target;
                    reached = 1u;
                }
            }
            else
            {
                reached = 1u;                           /* 本来就在目标上 */
            }

            /* 升频阶段爬到目标了就转匀速（只是状态标记，之后行为一样）。
             * 用 reached 标志而不是 ol_w >= w_target —— 目标为负时后者会误判。 */
            if ((M0_Param.ol_stage == OL_RAMP) && (reached != 0u))
            {
                M0_Param.ol_stage = OL_RUN;
            }
            break;
    }
}

/***********************************************************
 * 函数名  Moto_OpenLoop_VF()
 * @brief  根据电频率幅值计算开环输出电压
 * 输出    输出受配置母线电压对应的调制上限约束。
 ***********************************************************/
void Moto_OpenLoop_VF(void)
{
    const float f_e     = M0_Param.ol_w / _2PI;         /* 带符号电频率 Hz：负 = 反转 */
    const float f_abs   = fabsf(f_e);                   /* 电压【幅值】只看大小 */
    const float sgn     = (f_e >= 0.0f) ? (1.0f) : (-1.0f);
    const float u_limit = M0_Param.DC * 0.57735f;       /* SVPWM 线性区上限 Vdc/√3 */
    float       u;

    M0_Param.Ud = 0.0f;

    /* 先用绝对电频率求幅值，再统一施加方向，避免反转时抵消起动电压。 */
    u = M0_Param.ol_boost_v + M0_Param.ol_kvf * f_abs;

    /* 按配置电压 DC 限制幅值至 DC/√3，此处不读取实时母线采样。 */
    if (u > u_limit)
    {
        u = u_limit;
    }

    /* 按电频率符号决定 Uq 方向，零频时取正。 */
    M0_Param.Uq = sgn * u;
}

/***********************************************************
 * 函数名  Moto_OpenLoop_Angle()
 * @brief  积分开环电角速度并处理整圈回绕
 * @param  Ts 为本拍周期，单位 s。
 * 输出    更新 ol_theta、wt 和 w。电角度单位为 rad。
 ***********************************************************/
void Moto_OpenLoop_Angle(const float Ts)
{
    M0_Param.ol_theta += M0_Param.ol_w * Ts * OL_Dir;   /* OL_Dir = +1 正转 / -1 反转 */

    /* 将开环电角度归一到 [0, 2π)，与观测器角度范围一致。 */
    if (M0_Param.ol_theta >= _2PI) { M0_Param.ol_theta -= _2PI; }
    if (M0_Param.ol_theta <   0.0f) { M0_Param.ol_theta += _2PI; }

    M0_Param.w  = M0_Param.ol_w;
    M0_Param.wt = M0_Param.ol_theta;
}

/***********************************************************
 * 函数名  Moto_Open_Loop()
 * @brief  执行一拍 V/F 开环控制
 * 输出    更新电压、换相角、采样与调制。自动标定期间检查反馈并累积角差。
 ***********************************************************/
void Moto_Open_Loop(void)
{
    const float Ts       = M0_Param.Ts;                             /* 50 us */
    const float w_target = _2PI * M0_Param.ol_f_e_hz;               /* 目标电角速度 rad/s */
    const float dw_step  = _2PI * M0_Param.ol_accel_hz_s * Ts;      /* 每个中断的电角速度增量 */

    M0_Param.ol_t += Ts;

    /**** ① 状态机 ****/
    Moto_OpenLoop_Stage(w_target, dw_step);

    /**** ② V/F 算电压 ****/
    /* ALIGN 阶段由状态机直接给了 d 轴直流，这里不能覆盖掉它。 */
    if (M0_Param.ol_stage != OL_ALIGN)
    {
        Moto_OpenLoop_VF();
    }

    /**** ③ 推进电角度 ****/
    Moto_OpenLoop_Angle(Ts);

    /**** ④ 采电流 + 变换 ****/
    Moto_DSP(&M0_Param);

    /**** ⑤ 调制输出 ****/
    Moto_upDate(&M0_Param);

    Enc_Update();
    if (!Enc_IsHealthy())
    {
        /* 手动 V/F 无需编码器。自动标定丢失反馈时先停，主循环再清理。 */
        if (Calib_AutoBusy())
        {
            g_stop_reason = 8u;
            Moto_Set_State(moto_Stop);
        }
        return;
    }

    /**** ⑥b 编码器方向自检 + 电角度零点累计（转起来之后自动收敛）****/
    if (Calib_AutoBusy())
    {
        Calib_EncDirCheck();
        Calib_ThetaAccum();
    }

}


#define IF_ACC_RPM_S     (20.0f)  /* 保留常量，实际 I/F 加速度由运行参数 if_acc_rpm_s 决定。 */

/***********************************************************
 * 函数名  Moto_IF_Loop()
 * @brief  按 I/F 目标方向选择转矩电流并调用内环
 * 输出    启动对齐和角度推进由电流环完成。
 * @note   若自动切换已经接管，本拍直接返回。
 ***********************************************************/
void Moto_IF_Loop(void)
{
    /* IF_Mode 也要做自动切换判断。 */
    if (Moto_SL_AutoSwitch() != 0u)
    {
        /* 切换成功后立即返回，本拍不再写入开环参考。 */
        return;
    }

    /* I/F 只更新目标，角度积分由电流环执行。 */
    /* 仅在开环角度源下更新，避免覆盖刚切入的 SMO。 */
    if (M0_Param.cur_ang_src != CUR_ANG_SMO)
    {
        M0_Param.cur_ang_src = CUR_ANG_OL;
    }

    /* 先完成静态对齐，再给定旋转电流。 */
    if (M0_Param.ol_stage == OL_ALIGN)
    {
        /* 对齐电流由内环处理。 */
    }
    else
    {
        /* 电流给定：q 轴固定、d 轴 0 → 电流环闭环（非 Speed_Mode 时用 Iq_tgt） */
        M0_Param.Id_tgt = 0.0f;
        M0_Param.Iq_tgt = (M0_Param.if_target_rpm < 0.0f) ? (-M0_Param.if_iq)
                                                          : ( M0_Param.if_iq);
        /* 将 I/F 目标写入指令转速镜像，单位 rpm。 */
        M0_Param.n_cmd_rpm = M0_Param.if_target_rpm;
    }

    Moto_Current_Loop();
}
