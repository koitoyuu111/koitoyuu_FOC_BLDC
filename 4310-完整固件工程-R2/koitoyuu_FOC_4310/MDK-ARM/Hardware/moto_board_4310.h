/*============================================================================
 * 文件    moto_board_4310.h    4310 板级采样
 *
 * 函数索引
 *   ADC_To_Ampere()                    把扣除零偏的采样差值换算成安培
 ============================================================================*/

#ifndef MOTO_BOARD_4310_H
#define MOTO_BOARD_4310_H

/* 4310 板级接口。此文件集中描述 PWM、驱动使能、采样通道及电压电流换算。
 * ADC 的零偏与 raw 必须使用相同的码值尺度。更改过采样右移量时先复核满量程。
 * 默认 C 相用 -Ia-Ib 重构，ADC1 的第二秩接母线；不能直接改为三相直采。
 * 初始化、中断清标志、DMA、编码器接口仍由各自的芯片驱动处理。 */
#include <stdint.h>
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

#define PWM_Set_CCR_A(x)        (TIM1->CCR1 = (uint16_t)(x))
#define PWM_Set_CCR_B(x)        (TIM1->CCR2 = (uint16_t)(x))
#define PWM_Set_CCR_C(x)        (TIM1->CCR3 = (uint16_t)(x))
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
#if IC_SOURCE_DIRECT
#error "Board3 JDR2 is VBUS. Provide a separate board header for three-shunt sensing."
#endif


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
/* 函数名  ADC_To_Ampere()    功能  把扣除零偏的采样差值换算成安培 */
static inline float ADC_To_Ampere(float offset, uint32_t raw)
{
    return ((float)raw - offset) * ADCi_2_A * I_SENSE_SIGN;
}

/* 母线电压：R16=20K / R19=1K → 分压比 1/21 */
#define ADC_U_Gain              (1.0f / 21.0f)
#define ADCU_2_V                ( ADC_Vref_mV / ADC_MaxVal / ADC_U_Gain * 0.001f )   /* V/LSB */

#endif
