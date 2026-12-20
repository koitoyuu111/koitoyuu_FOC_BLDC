#ifndef __MY_MATH_H_
#define __MY_MATH_H_

/**** 头文件 ****/
#include "main.h"
#include <math.h>
#include "foc_algo.h"   /* 算法实现在这里（限幅/卷绕/PI/变换）*/

/* FOC 常用数学常数与工具（LUT 开关 _MATH_LUT_EN） */

/**** 常数 ****/
#define _PI                     (3.14159265f)       // PI
#define _2PI                    (6.28318530f)       // 2PI
#define _3PI_div_2              (4.71238898f)       // 3PI / 2
#define _SQRT3                  (1.73205080f)       // sqrt(3)
#define _SQRT3_div_2            (0.86602540f)       // sqrt(3) / 2
#define _SQRT3_div_3            (0.57735026f)       // sqrt(3) / 3 = 1/sqrt(3)
#define _2_div_SQRT3            (1.15470053f)       // 2 / sqrt(3)

#define _RPM_2_RADS             (0.10471976f)       // 2PI / 60
#define _RADS_2_RPM             (9.54929659f)       // 60 / 2PI

/**** 三角函数 / 绝对值 ****/
/* 三角函数改成查表。 */
#define _MATH_LUT_EN            (1)
#define _MATH_LUT_N             (1024)

#if (_MATH_LUT_EN)
void  _myMath_Init(void);
float _my_sinf(float x);
float _my_cosf(float x);
#define _mysin(x)               _my_sinf(x)
#define _mycos(x)               _my_cosf(x)
#else
#define _mysin(x)               sinf(x)
#define _mycos(x)               cosf(x)
#endif
/* 限幅统一走 foc_algo.h 的 foc_clamp（保留 _myClamp 名字，调用点不用改） */
#define _myClamp(x, lo, hi)     foc_clamp((x), (lo), (hi))


#endif // __MY_MATH_H_
