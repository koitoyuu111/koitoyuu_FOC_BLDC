#ifndef __MOTO_H_
#define __MOTO_H_

/* 板卡：1 = Board3 相线采样（INA240A1 20×，内部 OPAMP 不启动）
 * 0 = 旧板 Board2 低边采样（需 CubeMX 恢复 OPAMP1/2/3 + opamp.c/h） */
#define HW_BOARD3_INLINE_SENSE  (1)

/**** 头文件 ****/
#include "main.h"
#include "tim.h"
#include "adc.h"
#if !HW_BOARD3_INLINE_SENSE
#include "opamp.h"
#endif
#include "usart.h"
#include "_myMath.h"
#include "foc_algo.h"
#include "encoder.h"   /* 编码器模块（自带 g_enc 变量组） */


/*==============================================================================
 * 一、板级开关
 *============================================================================*/

#define ISR_PROBE_ENABLE        (1)     /* PC13 中断探针：电流环中断里翻转，量中断周期/占用率 */

#define DRV_EN_ENABLE           (0)     /* 驱动使能脚开关（0 = 不碰任何 GPIO） */
#define DRV_EN_PORT             GPIOE
#define DRV_EN_PIN              GPIO_PIN_7
#define DRV_EN_ON               GPIO_PIN_SET
#define DRV_EN_OFF              GPIO_PIN_RESET


/*==============================================================================
 * 二、定时器 / PWM
 *============================================================================*/

#define PWM_Set_CCR_A(x)        TIM1->CCR1 = (uint16_t)(x)
#define PWM_Set_CCR_B(x)        TIM1->CCR2 = (uint16_t)(x)
#define PWM_Set_CCR_C(x)        TIM1->CCR3 = (uint16_t)(x)
#define M_ARR                   ((float)TIM1->ARR)      /* 自动重装载值 4249 */

/* 占空比钳位：贴到 97% 以上 V0 采样窗口会被压窄，ADC 落进开关振铃 */
#define PWM_DUTY_MIN            (0.03f)
#define PWM_DUTY_MAX            (0.97f)
#define PWM_DutyClamp(d)        _myClamp((d), PWM_DUTY_MIN, PWM_DUTY_MAX)


/*==============================================================================
 * 三、ADC 采样通道映射（须与 CubeMX 注入组 Rank 一致）
 *============================================================================*/

#define ADC_Get_I_A()           ADC1->JDR1     /* Rank1: ADC1_CH12 = PB1 = A 相 */
#define ADC_Get_I_B()           ADC2->JDR1     /* Rank1: ADC2_CH3 = PA6 = B 相 */
#define ADC_Get_I_C()           ADC1->JDR2     /* 当前 = 母线电压码值，C 相走 Ic = −(Ia+Ib) */
#define ADC_Get_VBUS()          ADC1->JDR2     /* Rank2: ADC1_CH1 = PA0 = 母线电压 */

/* 注入组过采样倍率（16× 固定，配在 adc.c 的 USER CODE 里） */
#define ADC_OVS_RATIO_MAX       (16u)


/* C 相电流来源：0 = 重构 Ic = −(Ia+Ib)；1 = 直采 ADC1->JDR2 */
#define IC_SOURCE_DIRECT        (0u)


/*==============================================================================
 * 四、采样链口径
 * Board3：50mΩ 串在半桥中点↔电机侧，INA240A1 20V/V，REF 中点 1.65V
 * → S = 20 × 50mΩ = 1.00 V/A，量程 ±1.65A，1 LSB = 0.81mA
 *============================================================================*/

#define I_SENSE_SENS_V_PER_A    (1.0f)          /* 等效灵敏度 S = 增益 × 分流电阻 V/A */

#define ADC_Res_mOhm            (50.0f)         /* 分流电阻 mΩ（仅追溯用） */
#define ADC_I_Gain              ( I_SENSE_SENS_V_PER_A / (ADC_Res_mOhm * 0.001f) )
#define ADC_Vref_mV             (3300.0f)       /* ADC 参考电压 mV */
#define ADC_MaxVal              (4095.0f)       /* 12 位满量程 */

#define ADCi_2_A                ( ADC_Vref_mV / ADC_I_Gain / ADC_Res_mOhm / ADC_MaxVal )  /* A/LSB */
#define ADC_I_Range_A           (1.65f / (ADC_I_Gain * ADC_Res_mOhm * 0.001f))             /* 理论量程 A */

/* 采样符号：相线采样（IN+ = 半桥侧）→ 电流入电机时码值变大 → +1 */
#define I_SENSE_SIGN            (+1.0f)

/* 三相增益补偿：以 A 相为基准，Ic 是重构的不用单独补 */
#define I_SENSE_GAIN_A          (1.0000f)
#define I_SENSE_GAIN_B          (1.0675f)       /* = 1/0.9371，实测 Ib 偏低 */
#define I_SENSE_GAIN_C          (1.0000f)       /* 仅 C 相直采时用 */

/* 符号 + 增益一趟乘完 */
#define ADC_To_Ampere_G(offset, raw, g) \
        ( ((float)(raw) - (offset)) * ADCi_2_A * I_SENSE_SIGN * (g) )

/* 码值 → 安培（零点由 Moto_Current_Offset_Calib 上电校准） */
static inline float ADC_To_Ampere(float offset, uint32_t raw)
{
    return ((float)raw - offset) * ADCi_2_A * I_SENSE_SIGN;
}

/* 母线电压：R16=20K / R19=1K → 分压比 1/21 */
#define ADC_U_Gain              (1.0f / 21.0f)
#define ADCU_2_V                ( ADC_Vref_mV / ADC_MaxVal / ADC_U_Gain * 0.001f )   /* V/LSB */


/*==============================================================================
 * 五、4310 电机参数
 *============================================================================*/

#define M_4310_DC               (24.0f)         /* 母线电压 V（换电压必须同步改） */
#define M_4310_Rs               (5.23f)         /* 相电阻 Ω（0x5D 实测均值 5.22~5.23 Ω） */
#define M_4310_Ls               (0.00208f)      /* 相电感 H = 2.08 mH（0x5D 实测均值 2.06~2.10 mH） */
#define M_4310_Pole             (14.0f)         /* 极对数（24N28P） */
#define M_4310_Kt_pk            (0.217f)        /* 转矩常数 N·m/A（峰值口径） */
#define M_4310_Ke_LLrms         (18.5f)         /* 线反电势 V/krpm */
#define M_4310_Flux             (0.01033f)      /* 磁链 Wb */
#define M_4310_I_rated          (1.0f)          /* 额定电流 A（有效值） */
#define M_4310_I_stall          (1.83f)         /* 堵转电流 A（有效值） */


/*==============================================================================
 * 六、节拍
 *============================================================================*/

#define IF_RAMP_BYPASS_IF   (0u)    /* I/F 强拖段 0 = 按斜率爬，1 = 阶跃 */
#define IF_RAMP_BYPASS_SL   (1u)    /* SMO 闭环段 0 = 按斜率爬，1 = 阶跃 */

#define Cur_Loop_Fre            (20000.0f)      /* 电流环频率 = PWM 20 kHz */


/*==============================================================================
 * 七、开环运行参数
 *============================================================================*/

#define OL_Align_I_A            (0.50f)                     /* 对齐电流 A */
#define OL_Align_V              (OL_Align_I_A * M_4310_Rs)  /* 对齐电压 V（自动跟随 Rs） */
#define OL_Align_S              (1.5f)                      /* 对齐持续时间 s */

#define OL_VF_I_start_A         (0.40f)                     /* 起步目标电流 A */
#define OL_VF_Boost_V           (OL_VF_I_start_A * M_4310_Rs)   /* V/F 低频补偿电压 V */
#define OL_VF_Kvf_V_PerHz       (0.065f)                    /* V/F 斜率 V/Hz（= 2π·ψf） */

#define OL_ElecFreq_Hz          (10.0f)                     /* 目标电频率 Hz */
#define OL_Accel_Hz_PerS        (10.0f)                     /* 升频斜率 Hz/s */
#define OL_Dir                  (+1.0f)                     /* 旋转方向 +1 正转 / −1 反转 */

/* 电流环默认带宽 Hz（Kp/Ki 由它派生，0x44 可运行时改） */
#define CUR_BW_DEF_HZ           (800.0f)
#define CUR_KP_DEF              (_2PI * CUR_BW_DEF_HZ * M_4310_Ls)                  /* V/A */
#define CUR_KI_DEF              (_2PI * CUR_BW_DEF_HZ * M_4310_Rs / Cur_Loop_Fre)   /* V/A（= Ki×Ts 增量） */

#define CUR_BW_MIN_HZ           (20.0f)                     /* 带宽下限 */
#define CUR_BW_MAX_HZ           (2000.0f)                   /* 带宽上限（= fs/10） */
#define CUR_ANG_ENC             (1u)                        /* 角度源：编码器角 */
#define CUR_ANG_OL              (0u)                        /* 角度源：开环积分角 */
#define CUR_ANG_SMO             (2u)                        /* 角度源：SMO 观测角 */
#define CUR_TGT_MAX_A           (1.5f)                      /* Id/Iq 目标限幅 A（S=1.0V/A 正半轴仅到 1.65A） */


#define SL_CLOSE_N_MIN          (150.0f)    /* rpm，观测转速低于此不切入 */
#define SL_CLOSE_E_MIN          (0.80f)     /* V，反电势幅值门槛 */
#define SL_LOST_E_V             (0.50f)     /* V，运行中 |E| 低于此判失锁（≈33rpm） */
#define SL_LOST_REACQ           (3u)        /* 次，PLL 重捕获计数 ≥ 此判失锁 */
#define SL_ENC_XCHECK_EN        (0)         /* 编码器交叉校验开关，无感本体不需要 */
#define SL_LOST_DN_RPM          (400.0f)    /* rpm，|n̂ − n_real| 超此判跑飞（仅 XCHECK 开时有效） */
#define SL_LOST_N               (2000u)     /* 拍，连续 100 ms 才认失锁 */
#define SL_DN_LPF_K             (0.002f)    /* 转速差的低通系数（τ ≈ 25 ms），先滤再判 */

#define SL_SPD_GAIN_SCALE       (0.05f)     /* 无感速度环 Kp/Ki 同比缩放，压穿越到 PLL 带宽 1/3 */
#define SL_SPD_IQ_MAX_A         (0.50f)     /* A，无感速度环输出限幅 */
#define SL_IQ_HOLD_MAX_A        (0.03f)     /* A，切换瞬间灌进速度环积分器的初值上限 */
#define SL_SPD_SLEW_RPM_S       (200.0f)    /* rpm/s，无感闭环目标转速斜坡 */

#define SL_AUTO_UP_RPM          (160.0f)    /* rpm，升到此转速以上准备切无感 */
#define SL_AUTO_UP_E            (2.0f)      /* V，反电势最低要求（双保险） */
#define SL_AUTO_UP_N            (4000u)     /* 拍，统计窗口 200 ms */
#define SL_AUTO_DN_RPM          (120.0f)    /* rpm，掉到此转速以下退回 I/F */
#define SL_AUTO_DN_N            (2000u)     /* 拍，统计窗口 100 ms */
#define SL_AUTO_UP_PCT          (65u)       /* %，窗口内满足率超过此值就切 */
#define SL_AUTO_DN_PCT          (60u)       /* %，窗口内满足率超过此值就退 */

#define SL_REV_ENGAGE_EN        (1)         /* 1 = 反转也允许切无感；0 = 反转只走 I/F */
#define SL_ALIGN_DECAY          (0.9998f)   /* 切换时角度偏置每拍衰减系数，τ ≈ 0.25 s */
#define SL_ALIGN_EPS            (1e-4f)     /* rad，小于此偏置直接归零 */

#define CUR_FF_ENABLE           (1u)        /* 反电势/解耦前馈总开关 */
#define MOTOR_PSI_F             (OL_VF_Kvf_V_PerHz / _2PI)  /* 磁链 ψf Wb */
#define CUR_FF_DECOUPLE_SIGN    (1.0f)      /* 解耦项符号，异常翻 −1 */
#define CUR_AW_BACK             (0.1f)      /* 电压饱和时积分回灌比例 */
#define CUR_I_SLEW_A_PER_TICK   (0.30f)     /* A/拍，拍间电流变化钳位（物理上限 0.13 A/拍） */

#define SPD_KP_DEF              (0.003000f) /* 速度环 P：A/rpm（实测 J≈1.8e-5 下穿越 ≈55 Hz） */
#define SPD_KI_DEF              (0.1600f)   /* 速度环 I：A/(rpm·s)（零点 ≈8.5 Hz） */
/* 10 kHz 速度 PI 每拍反算系数。设为 0.25f 可复现 3.2.1 的制动。 */
#ifndef SPD_ZERO_BRAKE_AW
#define SPD_ZERO_BRAKE_AW      (0.06f)
#endif
#define SPD_BETA_DEF            (0.85f)     /* 2-DOF PI 设定值比例权重（压阶跃超调至 <2%） */

#define ANG_EN_DEF          (0u)        /* 角度环默认关闭（纯速度环低速） */
#define SPD_LOW_RPM         (30.0f)     /* 保留兼容字段（低速增益放大已取消） */
#define SPD_LOW_GAIN        (1.0f)      /* 低速增益固定 1.0×（不再放大） */
#define SPD_VLOW_RPM        (10.0f)     /* 保留兼容字段 */
#define SPD_VLOW_GAIN       (1.0f)      /* 超低速增益固定 1.0×（不再放大） */
#define SPD_FRIC_IQ         (0.0f)      /* A，库仑摩擦前馈电流（0 = 关） */
#define SPD_FRIC_MIN        (1.0f)      /* rpm，|目标| 超过此值才加摩擦前馈 */

#define ANG_KP_DEF          (480.0f)    /* 角度环 P：rpm/rad → 外环 ≈8 Hz */
#define ANG_SPD_MAX_DEF     (30.0f)     /* 角度环输出转速上限 rpm */
#define ANG_RPM_TH_DEF      (30.0f)     /* rpm，|目标转速| 低于此值才走角度环 */
#define ANG_LO_RPM          (0.3f)      /* rpm，低于此值不进角度环（目标 0 = 松） */



#define POS_KP_DEF          (480.0f)    /* 位置环 P：rpm/rad → 外环 ≈8 Hz */
#define POS_VMAX_DEF        (60.0f)     /* 位置环输出转速上限 rpm */
#define POS_ACC_RPM_S       (900.0f)    /* 位置轨迹角加速度 rpm/s（梯形规划） */

#define SPD_LOOP_DIV        (2u)        /* 速度外环分频：20kHz/2 = 10 kHz */
#define POS_LOOP_DIV        (20u)       /* 位置外环分频：20kHz/20 = 1 kHz */

#define COG_ENABLE          (1)         /* 抗齿槽补偿总开关（标定 0x38 / 开关 0x37 / 擦除 0x39） */
#define COG_RAMP_TICKS      (200u)      /* 20 kHz 下手动开关过渡 10 ms */

#define CUR_LPF_EN          (0)         /* 电流反馈二阶低通开关（高带宽让路，关） */
#define CUR_LPF_FC          (1500.0f)   /* 截止频率 Hz */
#define CUR_LPF_ZETA        (0.707f)    /* 阻尼比（巴特沃斯） */
#define SPD_IQ_MAX_A            (1.20f)     /* 速度环输出钳位 A */

#define CUR_REF_SLEW_A_PER_S    (5000.0f)   /* 电流目标爬升率 A/s（防指令阶跃冲击） */




/* VOFA 显示组：按子系统分类，12 通道/组，0x31 发 0~11 切换 */
#define VOFA_GRP_VF             (0u)    /* V/F 开环：电频率/设定转速/实测/wt/三相电流/Id/Iq/Uq/|U|/阶段 */
#define VOFA_GRP_IF             (1u)    /* I/F 开环：目标转速/实测/if_iq/Iq/Id/wt/编码器角/E_mag/n̂/|U|/升频 */
#define VOFA_GRP_CUR            (2u)    /* 电流环整定：Id/Iq/Id_tgt/Iq_tgt/Ud/Uq/|U|/Kp/Ki/三相电流 */
#define VOFA_GRP_SPD            (3u)    /* 速度环整定：目标/实测/spd_ref/Iq_tgt/Iq/积分/Kp/Ki/|U|/限幅/使能/低通 */
#define VOFA_GRP_POS            (4u)    /* 位置环整定：目标/斜坡/实测角/误差/速度目标/实测转速/Iq/|U|/Kp/限速/模式 */
#define VOFA_GRP_SL             (5u)    /* IF→SMO 无感速度环：观测角/角差/n̂/实测/E_mag/pll_err/锁定质量/重捕获/对齐量/斜坡目标 */
#define VOFA_GRP_CALIB          (6u)    /* 校准模式：theta_off/enc_dir/有效/结果/机械角/命令角/角差/Id/Iq/Kp/模式 */
#define VOFA_GRP_COG            (7u)    /* 齿槽标定：状态/坏bin/实时电流/峰值/补偿/bin/已采/表项/角误差/转速/Iq/垫底 */
#define VOFA_GRP_SERVO          (11u)
#define POS_LIMIT_DEG           (5760.0f) /* 每次使能的多圈目标范围为正负 16 圈 */
#define VOFA_GRP_ENCFIT         (10u)
#define VOFA_GRP_COMPARE        (9u)    /* 齿槽对照与编码器阶次分析 */
#define VOFA_GRP_IDENTIFY       (8u)    /* 参数辨识：阶段/结果/Id/Iq/Ud/Uq/Rs/Ls(mH)/V1/V2/稳态基准/电感计数 */

#define OL_ENC_EN               (1)     /* 上电默认读编码器；没接就置 0 */


/*==============================================================================
 * 八、枚举 / 结构体
 *============================================================================*/

enum Moto_State     /* 一级状态机 */
{
    moto_Stop = 0,      /* 停止 */
    moto_Calib,         /* 上电校准 */
    moto_Start          /* 运行 */
};

enum Moto_Mode      /* 二级状态机 */
{
    IDLE_Mode = 0,      /* 空闲 */
    Openloop_Mode,      /* 开环 */
    Current_Mode,       /* 力矩 */
    Speed_Mode,         /* 有感速度环 */
    Identify_Mode,      /* 参数自整定 */
    Position_Mode,      /* 位置环 */
    Velocity_Mode,      /* 速度（待做） */
    Location_Mode,      /* 位置（旧占位） */
    IF_Mode,            /* I/F 强拖 */
    SL_Speed_Mode       /* 无感速度环 */
};

enum OL_Stage       /* 开环三个小阶段 */
{
    OL_ALIGN = 0,       /* 对齐：d 轴灌直流把转子拉到 A 相轴线 */
    OL_RAMP,            /* 升频 */
    OL_RUN              /* 匀速 */
};

struct Moto_Param
{
    /**** 状态 ****/
    __IO enum Moto_State  State;
    __IO enum Moto_Mode   Mode;

    /**** 电机参数 ****/
    __IO float pos_acc, if_align, low_gain, vlow_gain;
    __IO float DC;          /* 母线电压 V */
    __IO float Rs;          /* 相电阻 Ω */
    __IO float Ls;          /* 相电感 H */
    __IO float vbus_v;      /* 母线电压 V（PA0 换算） */
    float      Pole;        /* 极对数（初始化后只读） */
    float      Ts;          /* 离散时间 s（初始化后只读） */
    float      ARR;         /* 定时器最大计数值（初始化后只读） */

    /**** 电角度（纯 ISR 内部热路径，去 __IO 以启用 FPU 寄存器缓存） ****/
    float      w;           /* 电角速度 rad/s */
    float      wt;          /* 电角度 rad */
    float      sin_wt;      /* sin(wt) */
    float      cos_wt;      /* cos(wt) */

    /**** 电压 / 电流（除 Iq/Id 供主循环标定读取外，其余均为 ISR 内部热路径） ****/
    float      Ud, Uq;          /* d/q 轴电压 V */
    __IO float Id, Iq;          /* d/q 轴电流 A */
    float      Ualpha, Ubeta;   /* α/β 轴电压 V */
    float      Ialpha, Ibeta;   /* α/β 轴电流 A */
    float      Ua, Ub, Uc;      /* 三相电压 V（已注入零序） */
    float      Ia, Ib, Ic;      /* 三相电流 A */

    /**** 目标值 ****/
    __IO float Id_tgt;      /* A */
    __IO float Iq_tgt;      /* A */

    /**** 校准数据（存 Flash，上电 Calib_Load 读回）****/
    __IO float   theta_off;         /* 电角度零点 rad */
    __IO float   enc_dir;           /* 编码器方向 +1 / −1 */
    __IO uint8_t calib_ok;          /* 1 = Flash 里有有效校准 */
    __IO uint8_t vofa_grp;          /* VOFA 显示组 */

    __IO float   cur_kp;            /* 电流环 P V/A */
    __IO float   cur_ki;            /* 电流环 I 增量 V/A */
    __IO float   cur_bw;            /* 电流环带宽 Hz（与 cur_kp/cur_ki 联动） */
    float        cur_i_d;           /* d 轴积分累加 V */
    float        cur_i_q;           /* q 轴积分累加 V */
    float        cur_umag;          /* 电压矢量模长 V（顶到 Vdc/√3 = 13.86 即限幅） */
    __IO uint8_t cur_ang_src;       /* 角度源 CUR_ANG_OL / ENC / SMO */

    __IO uint8_t  spd_en;           /* 速度环使能 */
    __IO float    spd_kp;           /* 速度环 P A/rpm */
    __IO float    spd_ki;           /* 速度环 I A/(rpm·s) */
    __IO float    spd_beta;         /* 速度环 2-DOF 设定值比例权重 0~1 */
    float         spd_ref_f;        /* 速度环设定值滤波内部状态 rpm */
    __IO float    spd_integ;        /* 速度环积分累加 A */
    __IO uint32_t sweep_tick;
    __IO uint16_t sweep_stable;
    __IO float    spd_target_rpm;   /* 速度目标 rpm（独立字段，不复用 Iq_tgt） */
    __IO float    spd_iq_max;       /* 速度环输出钳位 A */

    __IO uint8_t  sl_auto_en;       /* 无感自动切换使能（1 = 带滞环自动切/退，0 = 纯手动） */

    __IO uint8_t  ang_en;           /* 角度环使能（|目标| < ang_rpm_th 时生效） */
    __IO float    ang_tgt;          /* 目标机械角 rad（连续积分，每拍卷回） */
    __IO float    ang_kp;           /* 角度环 P：rpm/rad */
    __IO float    ang_spd_max;      /* 角度环输出转速上限 rpm */
    __IO float    ang_rpm_th;       /* 角度环启用阈值 rpm */
    __IO float    ang_err;          /* 角度误差 rad */
    __IO float    spd_ref;          /* 速度环实际用的目标 rpm（用户目标或角度环输出） */
    __IO uint8_t  ang_on;           /* 1 = 本拍角度环生效 */
    __IO uint8_t  smo_en;           /* 1 = SMO+PLL 观测器运行（只观测不闭环） */
    __IO float    smo_zero_off;     /* SMO 零偏 θ̂−wt 均值 rad */
    __IO float    smo_cal_sum;      /* 零偏校准累加器 */
    __IO uint16_t smo_cal_cnt;      /* 零偏校准计数 */
    __IO uint8_t  smo_cal_on;       /* 零偏校准进行中 */

    struct {
        __IO float request;             /* pending=1 时为弧度，其余位置命令为度 */
        __IO float ff;                  /* 速度前馈比例，0～1 */
        __IO float goal, ref, meas;     /* 终点、轨迹、滤波反馈，多圈连续角度（度） */
        __IO float velocity, accel;      /* 规划速度 RPM，规划加速度 RPM/s */
        __IO uint8_t pending;           /* 0 无，1 单圈，2 绝对，3 相对，4 三次往返 */
        __IO uint8_t phase;             /* 0 停，1～3 运动，4 整定，5 到位，11～14 保护 */
        __IO uint8_t auto_run, s_curve; /* 往返运行标志、32 拍速度平滑开关 */
        __IO uint8_t fit;               /* 位 0 修正测速，位 1 修正机械角 */
    } servo;
    __IO float    pos_tgt;          /* 位置目标机械角 rad */
    __IO float    pos_ref;          /* 斜坡后目标角 rad */
    __IO float    pos_kp;           /* 位置环 P：rpm/rad */
    __IO float    pos_vmax;         /* 位置环转速上限 rpm */
    __IO float    pos_err;          /* 位置误差 rad */


    __IO uint16_t cog_permille, cog_delay_us; /* 仅停机可改，存于 RAM */
    __IO int32_t cog_friction_ua;
    __IO uint8_t cog_friction_valid;
    __IO uint8_t  cog_en;           /* 1 = 齿槽前馈开 */
    __IO uint8_t  cog_cal;          /* 1 = 齿槽标定中（此时不加补偿） */
    __IO float    cog_hold_iq;      /* 标定期间 Iq 下限 A（0 = 不垫底） */
    __IO uint8_t  cog_spin;         /* 齿槽标定方式：1 = 匀速转扫描 */
    float         iq_applied_ref;   /* 矢量限幅后 PI 实际使用的 q 轴目标 */
    float         cog_comp;         /* 本拍加出的补偿电流 A */

    /**** 电流采样缓存（只 A/B 两相，C 相算出）****/
    __IO float    ADC_offet_Ia;     /* 电流零点（ADC 码值，可为小数） */
    __IO float    ADC_offet_Ib;
    __IO float    ADC_offet_Ic;     /* C 相零点（直采时用） */
    uint32_t      ADC_raw_Ia;       /* 最近一次原始码值 */
    uint32_t      ADC_raw_Ib;
    uint32_t      ADC_raw_Ic;       /* C 相原始码值 */

    /**** 开环状态 ****/
    __IO uint8_t ol_stage;          /* 开环阶段，取值见 OL_Stage */
    __IO float   ol_theta;          /* 开环电角度 rad */
    __IO float   ol_w;              /* 开环电角速度 rad/s */
    __IO float   if_iq;             /* I/F 强拖 q 轴电流 A */
    __IO float   if_acc_rpm_s;      /* I/F 升频斜率 rpm/s */
    __IO float   if_target_rpm;     /* I/F 目标转速 rpm（正负可反转） */
    __IO float   ol_t;              /* 当前小阶段计时 s */

    /**** 开环运行参数（上电取 OL_xxx 宏默认，运行中可 0x10~0x14 改）****/
    __IO float   ol_f_e_hz;         /* 目标电频率 Hz（负 = 反转，0 = 停） */
    __IO float   ol_accel_hz_s;     /* 升频斜率 Hz/s */
    __IO float   ol_align_i_a;      /* 对齐电流 A */
    __IO float   ol_boost_v;        /* V/F 低频补偿电压 V */
    __IO float   ol_kvf;            /* V/F 斜率 V/Hz */

    __IO float    n_cmd_rpm;        /* 开环设定转速 rpm */
};


/* 编码器电角度：转发到 encoder 模块，调用点写法保持不变 */
#define Moto_EncTheta()     Enc_Theta(M0_Param.theta_off, M0_Param.enc_dir, M0_Param.Pole)

/**** 全局变量（Moto_Task.c 里定义）****/
extern struct Moto_Param M0_Param;

extern volatile uint32_t g_adc_sequences;
extern volatile uint8_t g_init_step;
uint32_t Moto_HardwareFlags(void);
extern volatile uint8_t g_stop_reason;  /* 最后一次停机来源 0=没停过 1=0x02 2=0xFF 3=保存/擦除 4=切模式 5=标定流程 6=零点校准 7=兜底 8=反馈无效 9=电流零偏无效 10=初始化失败 11=跟随超限 12=堵转 13=定位超时 14=位置边界或反馈条件改变 */

extern uint8_t g_enc_dir_lock;  /* 编码器方向锁定 0=自动 1=手动（0x5F 设） */

void Moto_Identify_Start(void);
void Moto_Identify_Step(void);
void Moto_Identify_Abort(void);

/**** 函数 ****/
void Tune_Load(void);
void  Moto_Init(void);
void  Moto_NVIC_Init(void);             /* ADC1_2 中断优先级 + 使能 */
void  Moto_BoardGpio_Init(void);
void  Moto_Driver_Enable(void);
void  Moto_DSP(struct Moto_Param* moto);
void  Moto_upDate(struct Moto_Param* moto);
void  Moto_VOFA_BuildFrame(float *ch);
void  Moto_VOFA_Update(void);
uint8_t Moto_ControlledReinit(void);     /* 仅主循环，停机确认后受控重新初始化，绝不自动启动电机 */

void  Moto_FOC_Clark(struct Moto_Param* foc);
void  Moto_FOC_Park(struct Moto_Param* foc);
void  Moto_FOC_InvPark(struct Moto_Param* foc);
void  Moto_FOC_InvClark(struct Moto_Param* foc);
void  Moto_FOC_SVPWM_0(struct Moto_Param* foc);

uint8_t Moto_CurrentOffsetReady(void);   /* 1 = 本次电流零偏通过检查 */
uint8_t Moto_SamplingReady(void);        /* ADC / PWM 启动成功 */
uint8_t Moto_ConfirmStopped(void);       /* 仅主循环，等待停机输出装载后再写 Flash */
void  Moto_Set_State(enum Moto_State x);
void  Moto_Set_Mode(enum Moto_Mode x);

void  Moto_Current_SetBandwidth(float fc_hz);   /* 按带宽算 Kp/Ki（自动钳位） */


#endif // __MOTO_H_
