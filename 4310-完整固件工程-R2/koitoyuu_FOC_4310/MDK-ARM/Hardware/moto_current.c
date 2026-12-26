/* 电流环 + 电流零点校准

  组成：Cur_Slew / Cur_PI（PI 内核）、Moto_Current_Loop（含前馈 + SVPWM）、
        积分清零/复位、零点校准、电角度低通（Park 用的角度在这里定）。
  依赖：内部是电流环，被速度环 / 位置环 / I/F / 无感环调用。
 */

#include "Moto_Task.h"
#include "moto_damping.h"
#include "Calib.h"
#include "SMO.h"
#include "vofa.h"
#include <math.h>

/* 电流零点校准的累加次数：20 kHz 下 500 次 = 25 ms，够把 ADC 噪声平均掉 */
#define CALIB_CNT_MAX           (500u)

/* 只有完整的采样窗口才能发布一对新零偏，取消时保留上次测量供诊断。 */
static uint32_t s_offset_a, s_offset_b;
static uint16_t s_offset_count;
#if IC_SOURCE_DIRECT
static uint32_t s_offset_c;
#endif
static volatile uint8_t s_offset_ready;
static float s_id_f, s_iq_f;
static uint8_t s_feedback_valid;
static float s_u_al_prev, s_u_be_prev;

/* 目标电流斜坡后的实际值（复位时清零，见 Moto_Current_Reset） */
#include "moto_trace.inc"
static uint16_t s_cog_ticks;
static float s_id_ref = 0.0f;
static float s_iq_ref = 0.0f;

/* 仅用于有感力矩模式的给定阶跃实验，默认旁路。独立状态保留原斜坡限速。 */
static volatile uint8_t s_damping_enabled;
static float s_id_smooth, s_iq_smooth;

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

/* 电角度低通：可变截止频率一阶低通，fc 正比于转速（ANG_LPF_K_PER_RPM） */
#define ANG_LPF_EN          (1)         /*恢复为 1 —— 关它是错的 */
/* 电角度低通开关（1 = 开，关掉会在高带宽下吃相位） */
#define ANG_LPF_K_PER_RPM   (5.864e-4f) /* = 16π·14/60·50µs */
#define ANG_LPF_K_MIN       (0.002f)    /* 极低速下限（τ≈25ms） */
#define ANG_LPF_K_MAX       (0.600f)    /* 高速上限（≈1000 rpm 以上） */

static float s_ang_f = -100.0f;         /* -100 = 首拍哨兵（无条件跟随） */

void Moto_Angle_Reset(void)
{
    s_ang_f = -100.0f;
}

static float Moto_Angle_LPF(float th)
{
#if ANG_LPF_EN
    float x, kk, d;

    /* 首拍：直接跟随，不然从 0 爬到真实角要很久 */
    if (s_ang_f < -50.0f)
    {
        s_ang_f = th;
        return th;
    }

    x = ANG_LPF_K_PER_RPM * fabsf(g_enc.rpm);
    if (x > ANG_LPF_K_MAX) { x = ANG_LPF_K_MAX; }

    kk = x * (1.0f - 0.5f * x);         /* 1 - e^(-x) 的二阶近似 */
    if (kk < ANG_LPF_K_MIN) { kk = ANG_LPF_K_MIN; }

    /* 差值先卷到 ±π，跨 0/2π 才不会炸 */
    d = th - s_ang_f;
    if (d >  _PI) { d -= _2PI; }
    if (d < -_PI) { d += _2PI; }

    s_ang_f += kk * d;

    if (s_ang_f >= _2PI) { s_ang_f -= _2PI; }
    if (s_ang_f <   0.0f) { s_ang_f += _2PI; }

    return s_ang_f;
#else
    return th;
#endif
}


/***********************************************************
* @brief  斜坡限幅：把 cur 朝 tgt 推进一步（最多 step），返回新值
***********************************************************/
static float Cur_Slew(float cur, float tgt, float step)
{
    if (cur < tgt) { cur += step; if (cur > tgt) { cur = tgt; } }
    else if (cur > tgt) { cur -= step; if (cur < tgt) { cur = tgt; } }
    return cur;
}


/* @brief 单轴 PI（带积分抗饱和） */
static float Cur_PI(float tgt, float fb, float kp, float ki, float* integ, float ulim)
{
    return foc_pi(tgt - fb, kp, ki, integ, ulim);
}





/* @brief 只清 d/q 积分累加值（不清目标、不动 Ud/Uq） */
void Moto_Current_ClearInteg(void)
{
    M0_Param.cur_i_d = 0.0f;
    M0_Param.cur_i_q = 0.0f;
}


/* @brief 清电流环内部状态（进模式 / 停机 / 换角度源时调） */
void Moto_Current_Reset(void)
{
    Moto_Current_ClearInteg();

    /* 转速历史由编码器维护，切换电流环时只清本环状态。 */
    s_feedback_valid = 0u;
    s_u_al_prev = 0.0f;
    s_u_be_prev = 0.0f;
    s_cog_ticks = 0u;
    M0_Param.iq_applied_ref = 0.0f;
    Trace_Interrupted();
    M0_Param.cog_comp = 0.0f;
    M0_Param.Ud = 0.0f;
    M0_Param.Uq = 0.0f;

    /* |U| 也要一起清 —— 它在 Moto_Current_Loop() 里才更新，
     * 停机后不刷的话 VOFA 上会一直留着上次的电压模长，
     * 看着像"还有 10 V 在输出"。（CSV 上抓到过：停机后 Uq/Ud 都归 0，
     * 但 ch7 还挂着 0.0301 不动。） */
    M0_Param.cur_umag = 0.0f;

    s_id_ref = 0.0f;
    s_iq_ref = 0.0f;
    s_id_smooth = 0.0f;
    s_iq_smooth = 0.0f;

    /* 角度低通状态一起复位：不清的话重新启动首拍会从上一轮的角度
     * 慢慢爬过来，前几十毫秒的 Park 角是错的。 */
    Moto_Angle_Reset();
}


/* @brief 把 Iq 斜坡的内部状态直接顶到指定值（加） */
void Moto_Current_SetIqRef(float iq_a)
{
    if (!(iq_a == iq_a)) { iq_a = 0.0f; }        /* NaN 保护 */
    s_iq_ref = iq_a;
}


/* 补偿和斜坡叠加后统一限制参考矢量，保留 d/q 方向。 */
static void Cur_LimitReference(float* id, float* iq)
{
    const float mag2 = (*id) * (*id) + (*iq) * (*iq);
    if (mag2 > CUR_TGT_MAX_A * CUR_TGT_MAX_A)
    {
        const float k = CUR_TGT_MAX_A / sqrtf(mag2);
        *id *= k;
        *iq *= k;
    }
}

void Moto_Current_Loop(void)
{
    const float Ts   = M0_Param.Ts;
    const float ulim = M0_Param.DC * _SQRT3_div_3;      /* SVPWM 线性区上限 Vdc/√3 */
    const float step = CUR_REF_SLEW_A_PER_S * Ts;

    float id_ref;
    float iq_ref;
    float umag;
    float k;

    /* 在读取新样本后判定反馈时效，失效当拍停止，恢复后需重新启动。 */
    Enc_Update();
    if ((M0_Param.cur_ang_src == CUR_ANG_ENC) &&
        ((M0_Param.calib_ok == 0u) || (Enc_IsHealthy() == 0u)))
    {
        g_stop_reason = 8u;
        M0_Param.Id_tgt = 0.0f;
        M0_Param.Iq_tgt = 0.0f;
        M0_Param.spd_target_rpm = 0.0f;
        Moto_Set_State(moto_Stop);
        return;
    }

    /* ② 定角度 ---- */
    if (M0_Param.cur_ang_src == CUR_ANG_ENC)
    {
        /* 有感：角度直接来自编码器
         * 压掉 14 位编码器"跨码跳变"造成的台阶。详见 Moto_Angle_LPF 上面那段。
         * ⚠ 关掉做 A/B：把 ANG_LPF_EN 改 0 重编译，对比的 wt 与 Id/Iq 噪声。 */
        M0_Param.wt = Moto_Angle_LPF(Moto_EncTheta());

        /* 顺带把电角速度也拨出来（VOFA 要看，以后切 SMO 也要用）。
         * 符号：n_real_rpm 是由编码器增量算的，而 enc_dir 正是
         * "编码器计数与电角度正方向同向"的意思 → 乘上它就对。 */
        M0_Param.w = (g_enc.rpm / 60.0f) * _2PI * M0_Param.Pole * M0_Param.enc_dir;

        /*修：只有【力矩模式】显示"没有指令转速"。
         * 再调本函数】的 —— 于是有感速度环的目标转速曲线（/ch0/ch11）
         * 恒为 0，看着像"目标没发进去"。速度/位置环由各自的 PI 写这个值，
         * 力矩模式才归零。 */
        if (M0_Param.Mode == Current_Mode)
        {
            M0_Param.n_cmd_rpm = 0.0f;
        }
    }
    else if (M0_Param.cur_ang_src == CUR_ANG_SMO)
    {
        /* SMO 观测角闭环（第二阶段，起 0x67 切入） */
        float th = SMO.theta_e - M0_Param.smo_zero_off - g_sl_align_off;
        th = foc_wrap_2pi(th);

        /* 对齐量指数衰减到 0：每拍 ×0.9998 → τ = 0.25 s @20 kHz。
         * 0.63 rad 的初始量 → 等效 2.5 rad/s 的坐标系慢转（≈1.7 rpm），
         * 速度环带宽 55 Hz，完全跟得上，不会引起转矩脉动。 */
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

        M0_Param.wt = th;
        M0_Param.w  = SMO.omega_e;

        M0_Param.n_cmd_rpm = M0_Param.spd_target_rpm;
    }
    else
    {
        /* 开环角：角度自己积分（ALIGN → 按斜率升频 → 匀速）。 */
        M0_Param.ol_t += Ts;

        if ((M0_Param.Mode == IF_Mode) || (M0_Param.Mode == SL_Speed_Mode))
        {
            const float w_tgt = _2PI * (M0_Param.if_target_rpm * M0_Param.Pole / 60.0f);
#if (IF_RAMP_BYPASS_IF != 0u)
            /* 阶跃模式——dw_step 给得比目标本身还大，一拍就到。
             * ALIGN 段不受影响（它自己把 ol_w 钉 0），转子初定位照旧。 */
            Moto_OpenLoop_Stage(w_tgt, fabsf(w_tgt) + 1.0f);
#else
            Moto_OpenLoop_Stage(w_tgt,
                                _2PI * (M0_Param.if_acc_rpm_s * M0_Param.Pole / 60.0f) * Ts);
#endif
        }
        else
        {
            Moto_OpenLoop_Stage(_2PI * M0_Param.ol_f_e_hz,
                                _2PI * M0_Param.ol_accel_hz_s * Ts);
        }

        Moto_OpenLoop_Angle(Ts);
    }

    Moto_DSP(&M0_Param);

    /* ---- ③b 电流测量野值限幅（加）----
     * 拍间 |ΔI| 超过物理极限（Umax/L×Ts ≈ 0.26A）判为野值/极端瞬态 →
     * 钳到上一拍 ±0.3A。作用：野值不再被 PI 放大成 ±8V 电压脉冲
     * （之前 40s 内 412 次拍间跳变 → 饱和尖峰 631 点 → 电流波动大）。
     * 正常跟随（斜坡 30A/s = 每拍 1.5mA）绝不受影响。 */
    {
        float lim = CUR_I_SLEW_A_PER_TICK;
        if (s_feedback_valid != 0u)
        {
            float dd = M0_Param.Id - s_id_f;
            if (dd >  lim) M0_Param.Id = s_id_f + lim;
            if (dd < -lim) M0_Param.Id = s_id_f - lim;
            dd = M0_Param.Iq - s_iq_f;
            if (dd >  lim) M0_Param.Iq = s_iq_f + lim;
            if (dd < -lim) M0_Param.Iq = s_iq_f - lim;
        }
        s_id_f = M0_Param.Id;  s_iq_f = M0_Param.Iq;
        s_feedback_valid = 1u;
    }

    /* ④ 目标电流（斜坡）---- */
    id_ref = M0_Param.Id_tgt;
    iq_ref = M0_Param.Iq_tgt;

    /* I/F 的对齐段：强制灌 d 轴电流、q 轴给 0 ——
     * 转子被拉到"虚构坐标"的 d 轴上停住，从这一刻起角度才是已知的。
     * （这正是 I/F 启动能替代编码器的原因：先用电流把位置"造"出来。）*/
    if ((M0_Param.cur_ang_src == CUR_ANG_OL) && (M0_Param.ol_stage == OL_ALIGN))
    {
        id_ref = (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode) ? M0_Param.if_align : M0_Param.ol_align_i_a;
        iq_ref = 0.0f;
    }

    /* 22:30 已回滚到 11-10 的【直通】版本。 */
    if ((M0_Param.Mode == Speed_Mode) || (M0_Param.Mode == SL_Speed_Mode))
    {
        s_id_ref = id_ref;
        s_iq_ref = iq_ref;
    }
    else
    {
        s_id_ref = Cur_Slew(s_id_ref, id_ref, step);
        s_iq_ref = Cur_Slew(s_iq_ref, iq_ref, step);
    }

    /* 仅手动切换。过渡比例按控制拍计数，与测速纹波无关。 */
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
#endif

    /* ---- ⑤ d/q 各一个 PI，算出要施加的电压（只算【误差项】）----
     * q 轴的目标 = 斜坡后的值 + 齿槽前馈（前馈不走斜坡，见上）*/
    id_ref = s_id_ref;
    iq_ref = s_iq_ref;
    if ((s_damping_enabled != 0u) && (M0_Param.Mode == Current_Mode) &&
        (M0_Param.cur_ang_src == CUR_ANG_ENC))
    {
        /* 20 kHz 下极点 0.70，时间常数约 140 µs。仅平滑手动给定，
         * 保留原 PI、反馈、齿槽前馈和矢量限幅。停机直接复位，无滤波尾流。 */
        s_id_smooth += 0.30f * (id_ref - s_id_smooth);
        s_iq_smooth += 0.30f * (iq_ref - s_iq_smooth);
        id_ref = s_id_smooth;
        iq_ref = s_iq_smooth;
    }
    iq_ref += M0_Param.cog_comp;
    Cur_LimitReference(&id_ref, &iq_ref);
    M0_Param.iq_applied_ref = iq_ref;
    M0_Param.Ud = Cur_PI(id_ref, M0_Param.Id, M0_Param.cur_kp, M0_Param.cur_ki,
                         &M0_Param.cur_i_d, ulim);
    M0_Param.Uq = Cur_PI(iq_ref, M0_Param.Iq,
                         M0_Param.cur_kp, M0_Param.cur_ki, &M0_Param.cur_i_q, ulim);

    /* ⑤b 解耦前馈 + 反电势前馈（仅保留转速相关项，不叠 Rs·i_ref 以免与极点零点对消 PI 重复引入超调零点）---- */
#if CUR_FF_ENABLE
    {
        const float we  = M0_Param.w;               /* 电角速度 rad/s */
        const float iqr = iq_ref, idr = id_ref;
        M0_Param.Uq += we * (M0_Param.Ls * idr + MOTOR_PSI_F);
        M0_Param.Ud += -CUR_FF_DECOUPLE_SIGN * we * M0_Param.Ls * iqr;
    }
#endif

    /* 限【矢量模长】而不是分别限两个轴：
     * 分别限的话两轴可以同时顶到 Vdc/√3，合成矢量模长能到 √2 倍（≈1.41×），
     * 直接冲出 SVPWM 线性区 → 波形削顶、电流失控。 */
    umag = sqrtf((M0_Param.Ud * M0_Param.Ud) + (M0_Param.Uq * M0_Param.Uq));
    if (umag > ulim)
    {
        k = ulim / umag;
        /* 抗积分回灌（back-calculation，加）：
         * 电压饱和时 PI+前馈的总输出被砍，误差还在 → 积分器继续涨 → 深饱和，
         * 退饱和瞬间反冲。这里把【限幅砍掉的电压差】按 CUR_AW_BACK 比例
         * 从积分器里扣回来（V→V 同量纲），让积分器紧跟限幅后的真实输出。
         * 电压饱和（高速）时这就是电流环还能"稳住"的关键。 */
        M0_Param.cur_i_d += (M0_Param.Ud * k - M0_Param.Ud) * CUR_AW_BACK;
        M0_Param.cur_i_q += (M0_Param.Uq * k - M0_Param.Uq) * CUR_AW_BACK;
        M0_Param.Ud *= k;
        M0_Param.Uq *= k;
        umag = ulim;                            /* 限幅后的真实值 */
    }

    /* 存"真正加到电机上的电压模长"给 VOFA 整定组看（ch7）。
     * 它跟着 ulim（= Vdc/√3）跑，ch7 顶到 13.86 V 就是顶到 SVPWM 线性区上限了 ——
     * 这时候再加 Kp/Ki 都没用，得降目标电流或者升母线电压。 */
    M0_Param.cur_umag = umag;

    /* ⑥ 调制输出 + 自适应过采样 ---- */
    Moto_upDate(&M0_Param);
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE)
        Trace_Sample(id_ref, iq_ref);

    /* ⑥b SMO+PLL 观测器（接入，只观测不闭环）---- */
    if (M0_Param.smo_en != 0u)
    {
        SMO_Update(s_u_al_prev, s_u_be_prev,
                   M0_Param.Ialpha, M0_Param.Ibeta, Ts);
        s_u_al_prev = M0_Param.Ualpha;
        s_u_be_prev = M0_Param.Ubeta;

        /* SMO 零偏校准（0x5C 触发）：恒速下累计 2s 的 (θ̂−wt) 均值 */
        if (M0_Param.smo_cal_on != 0u)
        {
            float e0 = SMO.theta_e - M0_Param.wt;
            e0 = foc_wrap_pi(e0);
            M0_Param.smo_cal_sum += e0;
            M0_Param.smo_cal_cnt++;
            if (M0_Param.smo_cal_cnt >= 40000u)   /* 2 s @20kHz */
            {
                M0_Param.smo_zero_off = M0_Param.smo_cal_sum / (float)M0_Param.smo_cal_cnt;
                M0_Param.smo_cal_on   = 0u;
                M0_Param.smo_cal_cnt  = 0u;
                M0_Param.smo_cal_sum  = 0.0f;
            }
        }
    }

    /* ⑦ 上报：已挪到 Moto_Handler 末尾统一做 ---- */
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
    const uint32_t a = ADC_Get_I_A();
    const uint32_t b = ADC_Get_I_B();
    float off_a, off_b;
#if IC_SOURCE_DIRECT
    const uint32_t c = ADC_Get_I_C();
    float off_c;
    if ((c == 0u) || (c >= (uint32_t)ADC_MaxVal)) { goto invalid; }
    s_offset_c += c;
#endif
    if ((a == 0u) || (b == 0u) || (a >= (uint32_t)ADC_MaxVal) ||
        (b >= (uint32_t)ADC_MaxVal)) { goto invalid; }

    s_offset_a += a;
    s_offset_b += b;
    if (++s_offset_count < CALIB_CNT_MAX) { return; }

    off_a = (float)s_offset_a / (float)CALIB_CNT_MAX;
    off_b = (float)s_offset_b / (float)CALIB_CNT_MAX;
    if ((OffsetInRange(off_a, I_SENSE_GAIN_A) == 0u) ||
        (OffsetInRange(off_b, I_SENSE_GAIN_B) == 0u)) { goto invalid; }
#if IC_SOURCE_DIRECT
    off_c = (float)s_offset_c / (float)CALIB_CNT_MAX;
    if (OffsetInRange(off_c, I_SENSE_GAIN_C) == 0u) { goto invalid; }
    M0_Param.ADC_offet_Ic = off_c;
#else
    M0_Param.ADC_offet_Ic = 0.0f;
#endif
    M0_Param.ADC_offet_Ia = off_a;
    M0_Param.ADC_offet_Ib = off_b;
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
    s_offset_a = 0u;
    s_offset_b = 0u;
#if IC_SOURCE_DIRECT
    s_offset_c = 0u;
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
