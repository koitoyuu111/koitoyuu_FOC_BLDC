#ifndef MOTO_TRACE_H
#define MOTO_TRACE_H
#include <stdint.h>
enum { TRACE_IDLE, TRACE_ARMED, TRACE_ACTIVE, TRACE_READY, TRACE_ABORT };
#define TRACE_LEN 192u
#define TRACE_PRE 32u
/* Foreground commands only. The ADC ISR owns all samples until TRACE_READY. */
void Trace_Arm(uint8_t enable);
uint8_t Trace_Page(uint32_t page, uint32_t *words);
#endif
