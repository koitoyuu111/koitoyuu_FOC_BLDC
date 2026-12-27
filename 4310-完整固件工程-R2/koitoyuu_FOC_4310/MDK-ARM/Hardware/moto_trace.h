#ifndef MOTO_TRACE_H
#define MOTO_TRACE_H
#include <stdint.h>
enum { TRACE_IDLE, TRACE_ARMED, TRACE_ACTIVE, TRACE_READY, TRACE_ABORT };
/* 固定时长的测试只借用控制参考，不改用户目标。 */
#define BENCH_COG_HALF (4u * MOTO_CURRENT_HZ)
#define BENCH_COG_ACTIVE(m) ((m).cog_test_ticks != 0u && (m).cog_test_ticks <= BENCH_COG_HALF)
uint8_t Trace_PulseBegin(void);
#define TRACE_LEN 192u
#define TRACE_PRE 32u
/* 主循环负责命令，冻结就绪前仅 ADC 中断写样本。 */
void Trace_Arm(uint8_t enable);
uint8_t Trace_Page(uint32_t page, uint32_t *words);
#endif
