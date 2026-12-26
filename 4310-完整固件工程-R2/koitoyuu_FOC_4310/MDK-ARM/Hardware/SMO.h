#ifndef __SMO_H_
#define __SMO_H_

#include "main.h"

/* SMO（滑模观测器）+ PLL —— 无感转子位置估计
 * 相对教材的改进：sat 代替 sgn（抑抖振）、相位补偿用 PLL 自己的 ω̂、
 * 不需要 ψf（转速由 PLL PI 直接输出，自带符号）、anti-windup + 全程限幅。 */

/**** 总开关 ****/
#define SMO_ENABLE              (1)         /* 观测器常开（运行时由 smo_en 控制） */

/* 滑模增益自适应 0 = 固定 ks（自适应会闭环自激，已证伪） */
#define SMO_GAIN_ADAPTIVE       (0)
#define SMO_KS_FIXED            (10.0f)     /* V 固定增益：ks>|E| ⇒ 覆盖到 ≈659 rpm，上限 Udc/√3 */
#define SMO_KS_RATIO            (2.0f)      /* 仅自适应模式用 */
#define SMO_KS_MIN              (0.8f)      /* 自适应下限 */
#define SMO_KS_MAX              (12.0f)     /* 自适应上限 */

#define SMO_I_HAT_MAX           (3.0f)      /* A 观测电流硬限幅（防 NaN 污染全链） */
#define SMO_WRAP_LIM            (1.0e6f)    /* rad 超过此值视为数值异常，归零 */

/* 停机复位：E 低于此幅值持续 N 拍 → 清 PLL 积分与 ω̂ */
#define SMO_STOP_E_V            (0.05f)     /* V ≈3 rpm 反电势 */
#define SMO_STOP_N              (4000u)     /* 拍 200 ms */

/* 电机参数（与 Moto.h 第五节保持一致） */
#define SMO_RS_DEF              (5.23f)     /* 相电阻 Ω */
#define SMO_LS_DEF              (0.00208f)  /* 相电感 H = 2.08 mH */
#define SMO_FLUX_DEF            (0.01033f)  /* 永磁磁链 ψf Wb */
#define SMO_Pole                (14.0f)     /* 极对数 */

/* 边界层半宽 φ（单位 A）：决定 ks/φ 的噪声放大倍数，太小会把电流噪声放大 400× */
#define SMO_BOUNDARY_A          (0.05f)

/* 反电势低通：只滤噪声不压抖振，wc 可以取得较高
 * ⚠ wc 是角频率 rad/s，k = e^(-wc·Ts) 必须同步改 */
#define SMO_EMF_LPF_EN          (1)
#define SMO_WC_RAD              (8000.0f)   /* 截止角频率 rad/s ≈1273 Hz */
#define SMO_LPF_K               (0.670f)    /* = e^(-wc·Ts)，Ts = 50 µs */

/* PLL 过零重捕获（治快速反转卡 180°） */
#define SMO_PLL_REACQ_EN        (1)
#define SMO_REACQ_OK_V          (0.40f)     /* V 高于此才允许重捕获（≈26 rpm） */

/* 失锁判据：归一化相位误差 |pll_err|/|E| = |sin(Δθ)|，与转速无关 */
#define SMO_REACQ_SIN_TH        (0.45f)     /* 低通均值阈值（≈平均 27°；失锁时收敛到 0.64） */
#define SMO_REACQ_SIN_K         (0.002f)    /* 低通系数，τ ≈ 25 ms @20kHz */

/* PLL 归一化鉴相参数：
 * 鉴相误差按 SMO_PLL_EREF_V / max(|E|, SMO_PLL_ENORM_MIN) 归一化，
 * 使 50~1000 rpm 全速域内 PLL 带宽和阻尼比保持恒定，且在标称点 3.0V(~200rpm)
 * 与现有 g_smo_pll_kp=58.8 / g_smo_pll_ki=5240 100% 兼容。 */
#define SMO_PLL_ENORM_EN        (1)
#define SMO_PLL_EREF_V          (3.0f)      /* V 标称参考反电势（≈200 rpm） */
#define SMO_PLL_ENORM_MIN       (0.30f)     /* V 归一化下限（防零速除零，最大增益 10×） */

extern float g_smo_pll_kp;          /* PLL Kp 默认 58.8（200rpm / ωn=20Hz / ζ=0.707），0x6A 改 */
extern float g_smo_pll_ki;          /* PLL Ki 默认 5240，0x6B 改 */
#define SMO_PLL_W_MAX           (2000.0f)       /* 转速限幅 rad/s */
#define SMO_PLL_INT_MAX         (3000.0f)       /* 积分抗饱和上限 */

/* 相位补偿 θ̂_final = θ̂_pll + arctan(ω̂/wc)，ω̂ 自带符号，勿额外加符号 */
#define SMO_PHASE_COMP_EN       (1)

/*==============================================================================
 * 结构体 / 对外变量
 *============================================================================*/
typedef struct
{
    float Rs;               /* 相电阻 Ω */
    float Ls;               /* 相电感 H */
    float Flux;             /* 磁链 Wb */

    /**** 输出 ****/
    float theta_e;          /* 估计电角度 rad [0, 2π) */
    float omega_e;          /* 估计电角速度 rad/s（正 = 正转） */
    float n_rpm;            /* 机械转速 rpm */

    /**** 中间量 ****/
    float i_alpha_hat;      /* 观测电流 ĩα */
    float i_beta_hat;       /* 观测电流 ĩβ */
    float s_alpha;          /* 电流误差 sα = ĩα − iα */
    float s_beta;           /* 电流误差 sβ */
    float E_alpha_raw;      /* 滑模项原始输出（未滤波） */
    float E_beta_raw;
    float E_alpha;          /* 滤波后反电势估计 */
    float E_beta;
    float E_mag;            /* √(Eα²+Eβ²)，可与 ωφf 对照 */

    float dir;              /* E 矢量旋转方向 +1 正转 / −1 反转（鉴相器乘符号用） */

    float lock_quality;     /* 归一化相位误差低通值：锁定 0.05~0.15，失锁 →0.64 */

    uint16_t reacq_cnt;     /* 重捕获计数：每 10 ms 衰减 1，≥3 判失锁 */

    float pll_err;          /* PLL 相位误差 ε（已乘 dir） */
    float theta_pll;        /* 补偿前的 PLL 角度 */
    float theta_comp;       /* 补偿量 arctan(ω̂/wc) */
    float ks_used;          /* 本拍实际滑模增益 */

    /**** 内部状态 ****/
    float pll_integ;        /* PI 积分项 */
} SMO_t;

extern SMO_t SMO;

/*==============================================================================
 * 函数
 *============================================================================*/
void SMO_Init(void);
void SMO_SetParams(float rs, float ls);   /* 参数在线更新（0x5D 自整定后调用） */

void SMO_Reset(void);                     /* 强制复位：清 PLL 积分/ω̂/n̂/观测电流/E */

void SMO_Update(float u_alpha, float u_beta,
                float i_alpha, float i_beta,
                float Ts);

#endif /* __SMO_H_ */
