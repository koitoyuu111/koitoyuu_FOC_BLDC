/*============================================================================
 * 文件    foc_algo.h    独立 FOC 数学函数
 *
 * 函数索引
 *   foc_limit()                        原地执行对称限幅
 *   foc_clamp()                        将数值限制在上下界内
 *   foc_sat()                          将输入限制在 ±1
 *   foc_reduce_angle()                 对极大有限角度先取整圈余数
 *   foc_wrap_2pi()                     将角度折回一圈
 *   foc_wrap_pi()                      将角差折回以零为中心的一圈
 *   foc_lpf1()                         计算一阶低通输出
 *   foc_sin_lut()                      查表插值得到正弦值
 *   foc_cos_lut()                      利用相移查表得到余弦值
 *   foc_clarke()                       三相量转换到静止 αβ 坐标
 *   foc_park()                         静止坐标转换到旋转 dq 坐标
 *   foc_inv_park()                     旋转坐标转换到静止 αβ 坐标
 *   foc_inv_clarke()                   静止坐标转换到三相量
 *   foc_svpwm()                        注入共模分量调整三相调制电压
 *   foc_pi()                           按误差更新积分并限制控制输出
 *   foc_pi_init()                      初始化 PI 实例
 *   foc_pi_step()                      用实例状态执行一拍 PI
 *   foc_current_pi_tune()              按电机参数和带宽计算电流环增益
 ============================================================================*/

#ifndef __FOC_ALGO_H_
#define __FOC_ALGO_H_

/*
 * FOC 算法库（header-only，零硬件依赖）
 *
 * 移植说明：
 * 只依赖 <math.h> / <stdint.h> / <stddef.h>，不含任何 HAL / 寄存器 / 全局变量。
 * 拷这一个头文件到任意 C99 工程即可使用，函数全部 static inline。
 * 状态（积分器、滤波器历史值）由调用方持有，库本身无全局状态。
 */

#include <math.h>
#include <stdint.h>
#include <stddef.h>

/*============================ 数学常数 ============================*/
#define FOC_PI          (3.14159265f)
#define FOC_2PI         (6.28318531f)
#define FOC_SQRT3       (1.73205081f)
#define FOC_SQRT3_2     (0.86602540f)
#define FOC_SQRT3_3     (0.57735027f)
#define FOC_RPM2RAD     (0.10471976f)   /* 2π/60 */
#define FOC_RAD2RPM     (9.54929659f)   /* 60/2π */

/*============================ 通用工具 ============================*/

/* 限幅到 [-lim, +lim]（就地） */
/* 函数名  foc_limit()    功能  原地执行对称限幅 */
static inline void foc_limit(float *x, float lim)
{
    if (*x >  lim) { *x =  lim; }
    if (*x < -lim) { *x = -lim; }
}

/* 限幅到 [lo, hi]（返回） */
/* 函数名  foc_clamp()    功能  将数值限制在上下界内 */
static inline float foc_clamp(float x, float lo, float hi)
{
    return (x < lo) ? lo : ((x > hi) ? hi : x);
}

/* 饱和函数：|x|<=1 线性，超出钳 ±1（滑模观测器边界层用） */
/* 函数名  foc_sat()    功能  将输入限制在 ±1 */
static inline float foc_sat(float x)
{
    if (x >  1.0f) { return  1.0f; }
    if (x < -1.0f) { return -1.0f; }
    return x;
}

/* 正常角度在少量整圈内，保留原逐圈加减的浮点舍入。
 * 极大数的浮点间距可能超过 2π，逐圈减法将不再改变角度。
 * 仅大角走余数运算，非有限量原样传递，由控制入口识别并停机。 */
/* 函数名  foc_reduce_angle()    功能  对极大有限角度先取整圈余数 */
static inline float foc_reduce_angle(float angle_rad)
{
    if (fabsf(angle_rad) > 32.0f * FOC_2PI && isfinite(angle_rad)) {
        return fmodf(angle_rad, FOC_2PI);
    }
    return angle_rad;
}

/* 归一化到 [0, 2π)，极小负数加一圈后可能舍入为 2π。 */
/* 函数名  foc_wrap_2pi()    功能  将角度折回一圈 */
static inline float foc_wrap_2pi(float angle_rad)
{
    angle_rad = foc_reduce_angle(angle_rad);
    if (!isfinite(angle_rad)) return angle_rad;
    while (angle_rad >= FOC_2PI) angle_rad -= FOC_2PI;
    while (angle_rad < 0.0f) angle_rad += FOC_2PI;
    return angle_rad >= FOC_2PI ? 0.0f : angle_rad;
}

/* 最短角差，区间 [-π, π]。半圈时保留输入的正负方向。 */
/* 函数名  foc_wrap_pi()    功能  将角差折回以零为中心的一圈 */
static inline float foc_wrap_pi(float angle_rad)
{
    angle_rad = foc_reduce_angle(angle_rad);
    if (!isfinite(angle_rad)) return angle_rad;
    while (angle_rad > FOC_PI) angle_rad -= FOC_2PI;
    while (angle_rad < -FOC_PI) angle_rad += FOC_2PI;
    return angle_rad;
}

/* 一阶低通：y = a*x + (1-a)*y_prev，*state 为历史输出 */
/* 函数名  foc_lpf1()    功能  计算一阶低通输出 */
static inline float foc_lpf1(float *state, float x, float a)
{
    *state = a * x + (1.0f - a) * (*state);
    return *state;
}

/* 查表正弦（线性插值）。tab 需含 n+1 个点，n 为 2 的幂 */
/* 函数名  foc_sin_lut()    功能  查表插值得到正弦值 */
static inline float foc_sin_lut(const float *tab, uint32_t n, float x)
{
    float   u = x * ((float)n / FOC_2PI);
    int32_t i = (int32_t)u;
    float   f = u - (float)i;

    if (f < 0.0f) { f += 1.0f; i -= 1; }
    i &= (int32_t)(n - 1u);
    return tab[i] + f * (tab[i + 1] - tab[i]);
}

/* 函数名  foc_cos_lut()    功能  利用相移查表得到余弦值 */
static inline float foc_cos_lut(const float *tab, uint32_t n, float x)
{
    return foc_sin_lut(tab, n, x + FOC_PI * 0.5f);
}

/*============================ 坐标变换 ============================*/

/* Clarke（等幅值）：ABC → αβ */
/* 函数名  foc_clarke()    功能  三相量转换到静止 αβ 坐标 */
static inline void foc_clarke(float ia, float ib, float ic, float *alpha, float *beta)
{
    *alpha = (2.0f * ia - ib - ic) / 3.0f;
    *beta  = (ib - ic) * FOC_SQRT3_3;
}

/* Park：αβ → dq （sin_t=sin(θ), cos_t=cos(θ)） */
/* 函数名  foc_park()    功能  静止坐标转换到旋转 dq 坐标 */
static inline void foc_park(float alpha, float beta, float sin_t, float cos_t,
                            float *d, float *q)
{
    *d = beta * sin_t + alpha * cos_t;
    *q = beta * cos_t - alpha * sin_t;
}

/* 逆 Park：dq → αβ */
/* 函数名  foc_inv_park()    功能  旋转坐标转换到静止 αβ 坐标 */
static inline void foc_inv_park(float d, float q, float sin_t, float cos_t,
                                float *alpha, float *beta)
{
    *alpha = d * cos_t - q * sin_t;
    *beta  = d * sin_t + q * cos_t;
}

/* 逆 Clarke：αβ → ABC */
/* 函数名  foc_inv_clarke()    功能  静止坐标转换到三相量 */
static inline void foc_inv_clarke(float alpha, float beta, float *a, float *b, float *c)
{
    *a =  alpha;
    *b =  FOC_SQRT3_2 * beta - 0.5f * alpha;
    *c = -(FOC_SQRT3_2 * beta + 0.5f * alpha);
}

/* SVPWM：min-max 零序注入（等效 SVPWM，就地修改三相电压） */
/* 函数名  foc_svpwm()    功能  注入共模分量调整三相调制电压 */
static inline void foc_svpwm(float *a, float *b, float *c)
{
    float max = *a, min = *a;
    float v0;

    if (*b > max) { max = *b; }
    if (*c > max) { max = *c; }
    if (*b < min) { min = *b; }
    if (*c < min) { min = *c; }

    v0 = -0.5f * (max + min);
    *a += v0;
    *b += v0;
    *c += v0;
}

/*============================ 控制器 ============================*/

/* PI（指针式积分状态，就地抗饱和）。err = 目标 - 反馈 */
/* 函数名  foc_pi()    功能  按误差更新积分并限制控制输出 */
static inline float foc_pi(float err, float kp, float ki, float *integ, float ulim)
{
    float u;

    *integ += ki * err;
    if (*integ >  ulim) { *integ =  ulim; }
    if (*integ < -ulim) { *integ = -ulim; }

    u = kp * err + (*integ);
    if (u >  ulim) { u =  ulim; }
    if (u < -ulim) { u = -ulim; }
    return u;
}

/* PI 控制器对象（供移植工程使用；本工程用上面的指针式） */
typedef struct
{
    float kp;
    float ki;
    float integ;
    float ulim;
} FOC_PI_t;

/* 函数名  foc_pi_init()    功能  初始化 PI 实例 */
static inline void foc_pi_init(FOC_PI_t *p, float kp, float ki, float ulim)
{
    p->kp = kp; p->ki = ki; p->integ = 0.0f; p->ulim = ulim;
}

/* 函数名  foc_pi_step()    功能  用实例状态执行一拍 PI */
static inline float foc_pi_step(FOC_PI_t *p, float err)
{
    return foc_pi(err, p->kp, p->ki, &p->integ, p->ulim);
}

/* 按带宽整定电流环 PI：Kp = 2π·fc·L，Ki = 2π·fc·R·Ts */
/* 函数名  foc_current_pi_tune()    功能  按电机参数和带宽计算电流环增益 */
static inline void foc_current_pi_tune(float fc_hz, float L, float R, float Ts,
                                       float *kp, float *ki)
{
    *kp = FOC_2PI * fc_hz * L;
    *ki = FOC_2PI * fc_hz * R * Ts;
}

#endif /* __FOC_ALGO_H_ */
