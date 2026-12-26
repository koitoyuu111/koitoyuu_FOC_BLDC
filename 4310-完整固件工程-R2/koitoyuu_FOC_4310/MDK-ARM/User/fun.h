#ifndef __FUN_H_
#define __FUN_H_

#include <stdint.h>

/* MCU 复位主因分类（同时保留原始 RCC->CSR 7 位掩码 g_reset_flags） */
typedef enum
{
    RESET_CAUSE_UNKNOWN = 0u,   /* 未读到有效标志（如旧 Bootloader 未交接） */
    RESET_CAUSE_BOR     = 1u,   /* 掉电 / 欠压复位 (BORRSTF) */
    RESET_CAUSE_PIN     = 2u,   /* 外部 NRST 引脚复位 (PINRSTF) */
    RESET_CAUSE_SOFT    = 3u,   /* 软件复位 (SFTRSTF) */
    RESET_CAUSE_IWDG    = 4u,   /* 独立看门狗复位 (IWDGRSTF) */
    RESET_CAUSE_WWDG    = 5u,   /* 窗口看门狗复位 (WWDGRSTF) */
    RESET_CAUSE_LPWR    = 6u,   /* 低功耗异常复位 (LPWRRSTF) */
    RESET_CAUSE_OBL     = 7u    /* 选项字节加载复位 (OBLRSTF) */
} App_ResetCause_t;

extern uint32_t g_reset_csr_raw;    /* 原始 RCC->CSR[31:25] */
extern uint8_t  g_reset_flags;      /* 压缩 7 位标志位：bit0=OBL 1=PIN 2=BOR 3=SFT 4=IWDG 5=WWDG 6=LPWR */
extern uint8_t  g_reset_cause;      /* 主复位原因（App_ResetCause_t） */
extern uint8_t  g_reset_from_boot;  /* 1 = 经 Bootloader TAMP->BKP 交接；0 = 直读 RCC->CSR */

/* 由 main() 在 HAL_Init() 后尽早调用，记录并清除复位标志 */
void    App_ResetCause_Capture(void);
uint8_t App_ResetCause_Decode(uint32_t csr_raw);

/* 上电初始化 + 主循环入口，由 main() 调用一次 */
void setup(void);

#endif // __FUN_H_
