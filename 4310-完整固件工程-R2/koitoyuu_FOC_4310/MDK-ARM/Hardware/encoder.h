#ifndef __ENCODER_H_
#define __ENCODER_H_

/* ============================================================================
 *  磁编码器模块（MT6835，21 位，SPI 读）
 *
 *  自包含：SPI 初始化 / GPIO / 读角 / 野值剔除 / 测速 / 角度换算 全在这里，
 *  不依赖 Moto 的任何字段和控制逻辑 —— 换个工程拷这两个文件就能用。
 *
 *  只对外提供"角度"和"转速"，不关心上层是电流环还是速度环。
 * ==========================================================================*/

#include "main.h"

/* ---------------- 分辨率 ---------------- */
#define ENC_FIT_N           1024u
#define ENC_BITS            (21)                        /* MT6835 21 位 */
#define ENC_RES             (1u << ENC_BITS)            /* 2097152 码/圈 */
#define ENC_RES_I           ((int32_t)ENC_RES)          /* 有符号版，取模用 */
#define ENC_HALF_I          ((int32_t)(ENC_RES >> 1))   /* 过零阈值 1048576 */
#define ENC_RES_F           ((float)ENC_RES)            /* 2097152.0f，float 精确 */
#define ENC_COG_SHIFT       (ENC_BITS - 10)             /* 齿槽表 1024 点索引 >>11 (2048码/bin) */
#define ANG_ENC_RES         ENC_RES_F                   /* 兼容旧名 */

/* 单拍 1 码对应多少 rpm（20 kHz 采样） */
#define ENC_RPM_PER_CNT     (60.0f / (ENC_RES_F * (1.0f / 20000.0f)))

/* enc_delta 的累加拍数：40 × 50 µs = 2 ms（标定判方向用） */
#define ENC_DELTA_WIN       (40u)

/* 20 kHz 下最多外推 150 µs，失效后需连续一窗新样本才能恢复。 */
#define ENC_PREDICT_TICKS   (3u)
#define ENC_VALID_TICKS     (6u)

/* ---------------- 测速低通参数 ---------------- */
#define SPD_LPF_EN          (1)         /* 二阶低通开关 */
#define SPD_LPF_FC_DEF      (280.0f)    /* 默认截止 Hz（压 16x/24x 磁编微分噪声） */
#define SPD_LPF_FC_MIN      (50.0f)
#define SPD_LPF_FC_MAX      (2000.0f)
#define SPD_LPF_ZETA        (0.707f)    /* 巴特沃斯 */
#define ENC_SPD_ABS_MAX     (1500.0f)   /* 转速物理上限 rpm（防浮点异常） */

/* ============================================================================
 *  变量组
 * ==========================================================================*/
typedef struct
{
    volatile uint32_t raw;          /* 当前角度码值 0 ~ 2097151（已剔野） */
    volatile int32_t  delta;        /* 2 ms 累计增量（标定判方向用） */
    volatile float    rpm;          /* 滤波后机械转速 rpm（速度环用这个） */
    volatile float    rpm_raw;      /* 滤波前转速 rpm（诊断用） */
    volatile uint8_t  en;           /* 1 = 读编码器；0 = 跳过（不占中断时间） */
    volatile uint8_t  missed;       /* 连续无效样本数，255 饱和 */
    volatile uint32_t glitch;       /* 累计拦下的野值拍数 */
    volatile uint32_t timeout;      /* SPI/DMA 超时或传输错误 */
    volatile uint32_t losses;       /* 反馈从有效转为失效的累计次数 */
    /* Separate path for directed mechanical speed. The commutation angle never uses it. */
    volatile uint8_t fit_ready, fit_on, fit_count;
    volatile int8_t fit_dir;
    volatile float fit_error, fit_delta;
    volatile uint32_t accepted;
    int16_t fit_lut[ENC_FIT_N+1u]; /* microradians, periodic endpoint */
    float fit_history[6], fit_x1, fit_x2, fit_y1, fit_y2;
} Enc_Data_t;

extern Enc_Data_t g_enc;

/* ============================================================================
 *  接口
 * ==========================================================================*/

/* 初始化：时钟 / GPIO / SPI 参数 / CSN（自包含，不依赖 CubeMX 的 SPI 配置） */
void     Enc_Init(void);

/* 同步读取仅供中断启动前使用，超时沿用上次角度。 */
uint32_t Enc_ReadRaw(void);

/* 停机时在主循环开关采样。恢复采样后需重新确认有效帧。 */
void     Enc_SetEnabled(uint8_t en);
uint8_t  Enc_IsHealthy(void);

/* 每拍调用（20 kHz）：读角 → 剔野 → 差分 → 最小二乘测速 → 低通 → 写 g_enc */
void     Enc_Update(void);

/* 原始角 → 电角度 [0, 2π)
 * theta_off / enc_dir / pole 由上层给（本模块不持有电机参数） */
float    Enc_Theta(float theta_off, float enc_dir, float pole);

/* 原始角 → 机械角 [0, 2π)（物理方向） */
float    Enc_MechRad(void);

/* 原始角 → 与电角度同向的机械角 [0, 2π)（enc_dir < 0 时反向镜像） */
float    Enc_MechRadDir(float enc_dir);

/* 位置环用的机械角：一阶低通，Ts 为调用周期，enc_dir 为方向 ±1 */
float    Enc_MechFiltered(float Ts, float enc_dir, float offset);
void     Enc_MechFiltered_Reset(void);

/* 清测速历史。切模式和普通停机应保持连续采样。 */
void     Enc_Reset(void);

/* 运行时改测速低通截止频率（命令 0x33），自动重算系数 */
void     Enc_SetLpfFc(float fc_hz);
float    Enc_GetLpfFc(void);

#endif /* __ENCODER_H_ */
