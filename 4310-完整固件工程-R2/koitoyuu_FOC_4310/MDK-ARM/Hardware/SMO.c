/*============================================================================
 * 文件    SMO.c    滑模观测器和锁相环
 *
 * 函数索引
 *   smo_update_discrete()              更新电流模型离散系数
 *   smo_reacq_window()                更新最近三次重捕获的独立有效期
 *   smo_sat()                          限制滑模校正幅度
 *   smo_wrap()                         将相位折回单个电周期
 *   smo_fast_atan()                    近似计算相位补偿用的反正切
 *   SMO_Init()                         初始化电机模型和观测状态
 *   SMO_Update()                       更新电流估计、反电势、相位和转速
 *   SMO_SetParams()                    校验并同步模型参数
 *   SMO_Reset()                        清除动态估计状态，保留角度
 ============================================================================*/

#include "SMO.h"
#include "_myMath.h"
#include <math.h>

/* SMO + PLL 实现 */

SMO_t SMO;

/* PLL 增益（命令 0x6A / 0x6B 在线改），语义见 SMO.h。 */
float g_smo_pll_kp = 58.8f;
float g_smo_pll_ki = 5240.0f;

/* 归一化鉴相误差绝对值的低通结果，供重捕获判据使用。 */
static float   s_sphi_f = 0.0f;

/* E 矢量旋转方向估计（解决【反转失锁】） */
static float   s_e_alpha_p = 0.0f;
static float   s_e_beta_p  = 0.0f;
static float   s_cross_f   = 0.0f;

static uint16_t s_stop_cnt = 0u;
/* 每个事件独立计时。只需判定是否达到 3 次，按新到旧保留最近三个事件。 */
static uint16_t s_reacq_left[3];

/***********************************************************
 * 函数名  smo_reacq_window()
 * @brief  每拍更新过去 100 ms 的重捕获事件数，恰好到期的事件不再计入
 * @param  event 为 1 时本拍发生了实际的 PLL 重定位。
 ***********************************************************/
static void smo_reacq_window(uint8_t event)
{
    uint8_t i;
    for (i = 0u; i < 3u; ++i)
    {
        if (s_reacq_left[i]) { --s_reacq_left[i]; }
    }
    if (event)
    {
        s_reacq_left[2] = s_reacq_left[1];
        s_reacq_left[1] = s_reacq_left[0];
        s_reacq_left[0] = SMO_REACQ_WINDOW_N;
    }
    SMO.reacq_cnt = (uint16_t)((s_reacq_left[0] != 0u) + (s_reacq_left[1] != 0u) +
                               (s_reacq_left[2] != 0u));
}

/* 缓存电流模型离散系数 F = exp(−Rs·Ts/Ls)、G = (1−F)/Rs。
 * 初始化、更新电机参数或采样周期变化时重算，常规采样拍复用缓存。 */
static float    s_smo_F     = 0.95096f;
static float    s_smo_G     = 0.009166f;
static float    s_smo_ts    = 50e-6f;
static float    s_smo_phi_eff = SMO_BOUNDARY_A;

#define SMO_INV_2PI             (0.15915494309f)
#define SMO_INV_WC_RAD          (1.0f / SMO_WC_RAD)

/***********************************************************
 * 函数名  smo_update_discrete()
 * @brief  由相电阻、电感和采样周期计算离散系数及滑模边界层下限
 * @param  Ts 为电流采样周期，单位 s。仅参数或采样周期变化时重算。
 ***********************************************************/
static void smo_update_discrete(float Ts)
{
    float x, F, G, phi_min;

    if ((SMO.Ls <= 1e-5f) || (SMO.Rs <= 0.05f) || (Ts <= 0.0f)) { return; }

    s_smo_ts = Ts;
    x = (SMO.Rs * Ts) / SMO.Ls;
    F = expf(-x);
    G = (1.0f - F) / SMO.Rs;

    s_smo_F = F;
    s_smo_G = G;

    /* 离散稳定边界保底：要求 G * ks / phi <= 1.4，确保闭环极点 F - G*ks/phi 稳落 (-1, +1) 内 */
    phi_min = (SMO_KS_FIXED * G) / 1.4f;
    s_smo_phi_eff = (SMO_BOUNDARY_A > phi_min) ? SMO_BOUNDARY_A : phi_min;
}


/*==============================================================================
 * 文件内小工具
 *============================================================================*/

/***********************************************************
 * 函数名  smo_sat()
 * @brief  将归一化电流误差限制到滑模边界层
 * @return 边界层内线性输出，边界层外饱和到 ±1。
 ***********************************************************/
static float smo_sat(float x)
{
    if (x >  1.0f) return  1.0f;
    if (x < -1.0f) return -1.0f;
    return x;
}

/***********************************************************
 * 函数名  smo_wrap()
 * @brief  将电角度折回 [0, 2π)
 * @param  th 为电角度，单位 rad。非数值和异常大输入返回零。
 ***********************************************************/
static float smo_wrap(float th)
{
    int32_t k;

    if (!(th == th))                                    /* NaN */
    {
        return 0.0f;
    }
    if ((th > SMO_WRAP_LIM) || (th < -SMO_WRAP_LIM))    /* inf / 异常大数 */
    {
        return 0.0f;
    }
    if ((th >= 0.0f) && (th < _2PI))
    {
        return th;
    }
    k = (int32_t)(th * SMO_INV_2PI);
    th -= (float)k * _2PI;
    if (th <  0.0f) { th += _2PI; }
    if (th >= _2PI) { th -= _2PI; }
    return th;
}

/***********************************************************
 * 函数名  smo_fast_atan()
 * @brief  近似计算低通滤波造成的相位滞后
 * @param  x 为带符号电角速度与滤波截止角频率的比值。
 * @return 需要补偿的电角度，单位 rad。
 ***********************************************************/
static inline float smo_fast_atan(float x)
{
    return x / (1.0f + 0.28125f * x * x);
}


/*==============================================================================
 * 初始化（上电调一次）
 *============================================================================*/
/***********************************************************
 * 函数名  SMO_Init()
 * @brief  装入电机模型默认值，清零角度及观测历史
 ***********************************************************/
void SMO_Init(void)
{
    SMO.Rs = SMO_RS_DEF;
    SMO.Ls = SMO_LS_DEF;
    SMO.Flux = SMO_FLUX_DEF;
    SMO.theta_pll = 0.0f;
    SMO.theta_e = 0.0f;
    SMO_Reset();
    smo_update_discrete(1.0f / (float)MOTO_CURRENT_HZ);
}

/***********************************************************
 * 函数名  SMO_Update()
 * @brief  推进滑模电流模型，提取反电势并更新带方向的 PLL
 * @param  u_alpha、u_beta 为上一拍电压（V），i_alpha、i_beta 为本拍电流（A）。
 * @param  Ts 为电流采样周期，单位 s。
 * 输出    SMO.theta_e 为补偿后电角 rad，SMO.n_rpm 为带符号机械转速。
 * @note   低反电势持续达到停转门限后仍更新电流模型，但不再积分噪声。
 ***********************************************************/
void SMO_Update(float u_alpha, float u_beta,
                float i_alpha, float i_beta,
                float Ts)
{
    float ks, sac, sbc;
    uint8_t reacquired = 0u;
    float cos_th, sin_th, err, omega_fb, compang;

    /* 1. 滑模增益 ks */
#if (SMO_GAIN_ADAPTIVE)
    ks = SMO_KS_RATIO * fabsf(SMO.omega_e) * SMO.Flux;
    if (ks < SMO_KS_MIN) ks = SMO_KS_MIN;
    if (ks > SMO_KS_MAX) ks = SMO_KS_MAX;
#else
    ks = SMO_KS_FIXED;
#endif
    SMO.ks_used = ks;

    /*------------------------------------------------------------------
     * 2. 电流误差  s = ĩ - i   （估计 - 实际）
     * [!] 方向不能反！反了就是正反馈，直接发散。
     *----------------------------------------------------------------*/
    SMO.s_alpha = SMO.i_alpha_hat - i_alpha;
    SMO.s_beta  = SMO.i_beta_hat  - i_beta;

    /* 3. 滑模校正项 —— 用饱和函数 + 稳定保底边界层 s_smo_phi_eff */
    sac = smo_sat(SMO.s_alpha / s_smo_phi_eff);
    sbc = smo_sat(SMO.s_beta  / s_smo_phi_eff);

    SMO.E_alpha_raw = ks * sac;
    SMO.E_beta_raw  = ks * sbc;

    /* 4. 反电势低通（只滤噪声提取反电势供 PLL 用，不串入电流观测器内环） */
#if (SMO_EMF_LPF_EN)
    SMO.E_alpha = SMO_LPF_K * SMO.E_alpha + (1.0f - SMO_LPF_K) * SMO.E_alpha_raw;
    SMO.E_beta  = SMO_LPF_K * SMO.E_beta  + (1.0f - SMO_LPF_K) * SMO.E_beta_raw;
#else
    SMO.E_alpha = SMO.E_alpha_raw;
    SMO.E_beta  = SMO.E_beta_raw;
#endif

    if (!(SMO.E_alpha     == SMO.E_alpha))     { SMO.E_alpha     = 0.0f; }
    if (!(SMO.E_beta      == SMO.E_beta))      { SMO.E_beta      = 0.0f; }
    if (!(SMO.E_alpha_raw == SMO.E_alpha_raw)) { SMO.E_alpha_raw = 0.0f; }
    if (!(SMO.E_beta_raw  == SMO.E_beta_raw))  { SMO.E_beta_raw  = 0.0f; }

    SMO.E_mag = sqrtf(SMO.E_alpha * SMO.E_alpha + SMO.E_beta * SMO.E_beta);
    if (!(SMO.E_mag == SMO.E_mag)) { SMO.E_mag = 0.0f; }

    /* 反电势持续偏低时复位观测状态，防止 PLL 积分残留。 */
    if (SMO.E_mag < SMO_STOP_E_V)
    {
        if (s_stop_cnt < SMO_STOP_N) { s_stop_cnt++; }

        if (s_stop_cnt >= SMO_STOP_N)
        {
            SMO.pll_integ   = 0.0f;
            SMO.omega_e     = 0.0f;
            SMO.n_rpm       = 0.0f;
            SMO.i_alpha_hat = i_alpha;
            SMO.i_beta_hat  = i_beta;
            /* 保持 s_stop_cnt 不归零：继续停着就一直复位，不反复累加 */
        }
    }
    else
    {
        s_stop_cnt = 0u;
    }

    /* 5. 电流观测器（精确指数离散化 + 原始滑模项 E_raw 反馈，无低通内环滞后） */
    if (Ts != s_smo_ts) { smo_update_discrete(Ts); }
    SMO.i_alpha_hat = s_smo_F * SMO.i_alpha_hat + s_smo_G * (u_alpha - SMO.E_alpha_raw);
    SMO.i_beta_hat  = s_smo_F * SMO.i_beta_hat  + s_smo_G * (u_beta  - SMO.E_beta_raw);

    /* 数值安全阀 */
    if (!(SMO.i_alpha_hat == SMO.i_alpha_hat)) { SMO.i_alpha_hat = i_alpha; }
    if (!(SMO.i_beta_hat  == SMO.i_beta_hat )) { SMO.i_beta_hat  = i_beta;  }
    if (SMO.i_alpha_hat >  SMO_I_HAT_MAX) { SMO.i_alpha_hat =  SMO_I_HAT_MAX; }
    if (SMO.i_alpha_hat < -SMO_I_HAT_MAX) { SMO.i_alpha_hat = -SMO_I_HAT_MAX; }
    if (SMO.i_beta_hat  >  SMO_I_HAT_MAX) { SMO.i_beta_hat  =  SMO_I_HAT_MAX; }
    if (SMO.i_beta_hat  < -SMO_I_HAT_MAX) { SMO.i_beta_hat  = -SMO_I_HAT_MAX; }

    /* 保留电流预测以检测重新起转。持续低反电势时不允许同拍 PLL 覆盖零速。 */
    if (s_stop_cnt >= SMO_STOP_N)
    {
        SMO.pll_err = 0.0f;
        SMO.lock_quality = 0.0f;
        SMO.reacq_cnt = 0u;
        s_reacq_left[0] = s_reacq_left[1] = s_reacq_left[2] = 0u;
        s_sphi_f = 0.0f;
        s_e_alpha_p = s_e_beta_p = s_cross_f = 0.0f;
        return;
    }

    /* 6. PLL 锁相环 */
    /* 先算相位误差 —— 失锁检测要用它 */
    cos_th = _mycos(SMO.theta_pll);
    sin_th = _mysin(SMO.theta_pll);

    /* 先估旋转方向，再算鉴相误差。 */
    {
        const float cross = SMO.E_alpha * s_e_beta_p - SMO.E_beta * s_e_alpha_p;
        s_e_alpha_p = SMO.E_alpha;
        s_e_beta_p  = SMO.E_beta;
        s_cross_f  += 0.01f * (cross - s_cross_f);
    }
    SMO.dir = (s_cross_f >= 0.0f) ? -1.0f : 1.0f;

    /* 原始鉴相（已乘方向符号） */
    err = (-SMO.E_alpha * cos_th - SMO.E_beta * sin_th) * SMO.dir;

#if (SMO_PLL_REACQ_EN)
    /* 重捕获判据：归一化 |sin(Δθ)| 持续超阈值则直接由 atan2 重定位 */
    if (SMO.E_mag > SMO_REACQ_OK_V)
    {
        float sphi = fabsf(err) / (SMO.E_mag + 0.02f);

        s_sphi_f += SMO_REACQ_SIN_K * (sphi - s_sphi_f);
        SMO.lock_quality = s_sphi_f;    /* 暴露给外部做失锁判据 */

        if (s_sphi_f > SMO_REACQ_SIN_TH)
        {
            /* 正转 E = (-|E|sinθ, +|E|cosθ) → atan2 - π/2；
             * 反转 E = (+|E|sinθ, -|E|cosθ) → atan2 + π/2，统一写 -dir*π/2 */
            float th_e = atan2f(SMO.E_beta, SMO.E_alpha) - (SMO.dir * (_PI * 0.5f));
            th_e = smo_wrap(th_e);

            SMO.theta_pll = th_e;
            s_sphi_f      = 0.0f;       /* 清零误差统计，下次重捕获需要重新累计。 */

            reacquired = 1u;

            /* 用新相位和方向符号重算本拍误差 */
            cos_th = _mycos(th_e);
            sin_th = _mysin(th_e);
            err    = (-SMO.E_alpha * cos_th - SMO.E_beta * sin_th) * SMO.dir;
        }
    }
    else
    {
        s_sphi_f = 0.0f;
        SMO.lock_quality = 0.0f;       /* 低反电势时不沿用上一次的鉴相误差。 */
    }

#endif
    smo_reacq_window(reacquired);

#if (SMO_PLL_ENORM_EN)
    /* 全速域反电势幅值归一化：使 PLL 带宽与阻尼比不随转速漂移，
     * 参考点 SMO_PLL_EREF_V=3.0V(~200rpm) 与原 Kp/Ki 参数口径兼容。 */
    {
        float e_norm = (SMO.E_mag > SMO_PLL_ENORM_MIN) ? SMO.E_mag : SMO_PLL_ENORM_MIN;
        err *= (SMO_PLL_EREF_V / e_norm);
    }
#endif

    SMO.pll_err = err;

    if (!(err == err)) { err = 0.0f; }

    /* PI 的积分项（带抗饱和限幅） */
    SMO.pll_integ += g_smo_pll_ki * err * Ts;
    if (!(SMO.pll_integ == SMO.pll_integ)) { SMO.pll_integ = 0.0f; }   /* NaN 复位 */
    if (SMO.pll_integ >  SMO_PLL_INT_MAX) SMO.pll_integ =  SMO_PLL_INT_MAX;
    if (SMO.pll_integ < -SMO_PLL_INT_MAX) SMO.pll_integ = -SMO_PLL_INT_MAX;

    /* PI 输出就是转速估计 */
    omega_fb = SMO.pll_integ + g_smo_pll_kp * err;
    if (!(omega_fb == omega_fb)) { omega_fb = 0.0f; SMO.pll_integ = 0.0f; }  /* NaN 复位 */
    if (omega_fb >  SMO_PLL_W_MAX) omega_fb =  SMO_PLL_W_MAX;
    if (omega_fb < -SMO_PLL_W_MAX) omega_fb = -SMO_PLL_W_MAX;

    SMO.omega_e = omega_fb;
    SMO.n_rpm   = omega_fb * (60.0f / (_2PI * SMO_Pole));

    /* 积分得到角度 */
    SMO.theta_pll = smo_wrap(SMO.theta_pll + omega_fb * Ts);

    /* 7. 相位补偿 —— 快速有理近似替代 atan2f(omega_fb, SMO_WC_RAD) */
#if (SMO_PHASE_COMP_EN)
    compang = smo_fast_atan(omega_fb * SMO_INV_WC_RAD);
    SMO.theta_comp = compang;
    SMO.theta_e    = smo_wrap(SMO.theta_pll + compang);
#else
    SMO.theta_comp = 0.0f;
    SMO.theta_e    = SMO.theta_pll;
#endif
}

/***********************************************************
 * 函数名  SMO_SetParams()
 * @brief  分别校验并同步电流模型参数，刷新离散系数
 * @param  rs 为相电阻（Ω），ls 为相电感（H）。越界项沿用当前值。
 ***********************************************************/
void SMO_SetParams(float rs, float ls)
{
    if (rs > 0.1f && rs < 50.0f)  SMO.Rs = rs;      /* 合理范围护栏 */
    if (ls > 1e-4f && ls < 0.1f)  SMO.Ls = ls;
    smo_update_discrete(s_smo_ts);
}

/***********************************************************
 * 函数名  SMO_Reset()
 * @brief  清除电流预测、反电势、方向统计和锁相历史
 * @note   保留模型参数、PLL 相位和最近的输出角。再次接管前须重新满足切入条件。
 ***********************************************************/
void SMO_Reset(void)
{
    SMO.pll_integ   = 0.0f;
    SMO.pll_err     = 0.0f;
    SMO.omega_e     = 0.0f;
    SMO.n_rpm       = 0.0f;

    SMO.i_alpha_hat = 0.0f;
    SMO.i_beta_hat  = 0.0f;
    SMO.s_alpha     = 0.0f;
    SMO.s_beta      = 0.0f;

    SMO.E_alpha_raw = 0.0f;
    SMO.E_beta_raw  = 0.0f;
    SMO.E_alpha     = 0.0f;
    SMO.E_beta      = 0.0f;
    SMO.E_mag       = 0.0f;

    s_stop_cnt = 0u;
    s_sphi_f   = 0.0f;
    SMO.reacq_cnt = 0u;
    SMO.lock_quality = 0.0f;
    SMO.theta_comp = 0.0f;
    SMO.ks_used = 0.0f;
    s_reacq_left[0] = s_reacq_left[1] = s_reacq_left[2] = 0u;

    /* 清除上次方向，允许下一次以相反转向起步。 */
    s_e_alpha_p = 0.0f;
    s_e_beta_p  = 0.0f;
    s_cross_f   = 0.0f;
    SMO.dir     = 1.0f;
}
