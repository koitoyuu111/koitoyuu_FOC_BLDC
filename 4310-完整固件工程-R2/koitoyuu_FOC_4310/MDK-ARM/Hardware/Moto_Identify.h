#ifndef __MOTO_IDENTIFY_H_
#define __MOTO_IDENTIFY_H_

#include <stdint.h>

/* 在线辨识相电阻、相电感、编码器方向和零点。结果更新至 RAM。 */

extern volatile float IDN_dbg_u, IDN_dbg_i1, IDN_dbg_i2, IDN_dbg_st;
extern volatile float IDN_dbg_iref, IDN_dbg_lscnt;

uint8_t Moto_Identify_TakeSaveFlag(void);   /* 读取并清除预留的保存请求。当前成功路径不置位。 */
void Moto_Identify_Start(void);     /* 0x5D 触发：切 Identify_Mode 并复位状态机 */
void Moto_Identify_Step(void);      /* Identify_Mode 下每拍（20kHz）调用        */

#endif
