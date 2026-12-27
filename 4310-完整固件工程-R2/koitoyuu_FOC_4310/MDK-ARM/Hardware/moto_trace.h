#ifndef MOTO_TRACE_H
#define MOTO_TRACE_H
#include <stdint.h>
enum { TRACE_IDLE, TRACE_ARMED, TRACE_ACTIVE, TRACE_READY, TRACE_ABORT };
#define TRACE_LEN 192u
#define TRACE_PRE 32u
/* 主循环负责命令，冻结就绪前仅 ADC 中断写样本。 */
void Trace_Arm(uint8_t enable);
uint8_t Trace_Page(uint32_t page, uint32_t *words);
#endif
