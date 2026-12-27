#ifndef MOTO_TIMING_H
#define MOTO_TIMING_H

/* 调度基准是 ADC 注入组完成事件，不是主循环的 HAL 毫秒时钟。
 * 保持整数频率用于数组长度、计数和编译期检查，参与物理量运算才转 float。
 * 更换板卡必须同步定时器触发、采样窗口、滤波与 PI 整定，不能只改此处。 */
#ifndef MOTO_CURRENT_HZ
#define MOTO_CURRENT_HZ 20000u
#endif
#ifndef SPD_LOOP_DIV
#define SPD_LOOP_DIV 2u
#endif
#ifndef POS_LOOP_DIV
#define POS_LOOP_DIV 20u
#endif

#if MOTO_CURRENT_HZ == 0 || MOTO_CURRENT_HZ > 32000u
#error "Invalid sampling rate for 16-bit calibration counters"
#elif SPD_LOOP_DIV == 0 || POS_LOOP_DIV == 0 || SPD_LOOP_DIV > 255u
#error "Invalid control loop divider"
#elif POS_LOOP_DIV % SPD_LOOP_DIV || POS_LOOP_DIV / SPD_LOOP_DIV > 255u
#error "Position period must be an integer multiple of the speed period"
#elif MOTO_CURRENT_HZ % POS_LOOP_DIV
#error "Position rate must be integral in Hz"
#endif

#define MOTO_SPEED_HZ       (MOTO_CURRENT_HZ / SPD_LOOP_DIV)
#define MOTO_POSITION_HZ    (MOTO_CURRENT_HZ / POS_LOOP_DIV)
#define MOTO_POS_SPEED_DIV  (POS_LOOP_DIV / SPD_LOOP_DIV)
#define MOTO_POSITION_DT_S  ((float)POS_LOOP_DIV / (float)MOTO_CURRENT_HZ)
#define Cur_Loop_Fre        ((float)MOTO_CURRENT_HZ)  /* 兼容已有电流增益和采样周期公式 */

/* 不足一拍向上取整，保护或到位确认的持续时间不短于设定毫秒数。
 * 用于编译期常量，最长 2000 ms。改变频率后仍需复测实际截止时间。 */
#define MOTO_TICKS_MS(hz, ms) (((hz) * (ms) + 999u) / 1000u)
#define POS_TICKS_MS(ms)      MOTO_TICKS_MS(MOTO_POSITION_HZ, ms)
#define COG_RAMP_TICKS        MOTO_TICKS_MS(MOTO_CURRENT_HZ, 10u)
#define OFFSET_SAMPLE_COUNT   MOTO_TICKS_MS(MOTO_CURRENT_HZ, 25u)
#define SMO_BIAS_TICKS        MOTO_TICKS_MS(MOTO_CURRENT_HZ, 2000u)

#define SWEEP_BASE_RPM        400.0f
#define SWEEP_AMPLITUDE_RPM   20.0f
#define SWEEP_STABLE_TICKS    MOTO_TICKS_MS(MOTO_SPEED_HZ, 500u)
#define SWEEP_SLOT_TICKS      MOTO_TICKS_MS(MOTO_SPEED_HZ, 2000u)
#define SWEEP_ACTIVE_TICKS    MOTO_TICKS_MS(MOTO_SPEED_HZ, 1800u)
#if MOTO_SPEED_HZ <= 280u
#error "Sampling too slow for 140 Hz sweep"
#endif

#endif
