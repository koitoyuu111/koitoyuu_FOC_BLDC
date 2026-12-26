#ifndef MOTO_DAMPING_H
#define MOTO_DAMPING_H

#include <stdint.h>

/* 电流给定平滑。只在停机时接受 0 / 1，成功返回 1。设置只存于 RAM。 */
uint8_t Moto_Current_SetDamping(uint8_t enabled);
uint8_t Moto_Current_GetDamping(void);

#endif
