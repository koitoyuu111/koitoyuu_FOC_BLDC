#include "fun.h"

#include "main.h"
#include "Moto.h"               /* Moto_BoardGpio_Init / Moto_Init / Moto_Driver_Enable */
#include "Moto_Identify.h"      /* Moto_Identify_TakeSaveFlag */
#include "Stspin32G4.h"         /* Stspin_Init */
#include "vofa.h"               /* VOFA_Init / VOFA_Poll */
#include "Calib.h"              /* Calib_AutoPoll / Calib_Save / Cog_* */
#include "ota.h"                /* Ota_Poll */


/* ============================================================================
 *  上电初始化 + 主循环
 *
 *  分工：控制全在 ADC 中断里（Moto.c），本文件只负责两件事 ——
 *    ① 按依赖顺序把各模块点起来
 *    ② 在主循环推进"不能进中断"的活（通信、标定、Flash 保存）
 *
 *  ⚠ CubeMX 的 NVIC 页不要勾 "ADC1 and ADC2 global interrupt"，
 *    否则 stm32g4xx_it.c 会生成同名 ADC1_2_IRQHandler → L6200E 重复定义。
 * ==========================================================================*/
void setup(void)
{
    /* ---- 1. 板级 GPIO：中断探针、驱动使能脚（CubeMX 里没配，这里补）---- */
    Moto_BoardGpio_Init();

    /* ---- 2. 上位机通信：串口 / USB（端口开关见 comm_port.h）---- */
    VOFA_Init();

    /* ---- 3. 驱动芯片 STSPIN32G4（I2C3）
     *  读 STATUS → 解锁 → VCC 改 12V → 清锁存故障 → 上锁
     *  必须在 Moto_Init 之前：上电锁存的故障不清，栅极驱动一直锁死，
     *  而 MCU 侧 PWM 波形却完全正常。失败时 Moto_Init 保持停机，通信主循环继续。 */
    (void)Stspin_Init();

    /* ---- 4. 电机：清 CCR → ADC 自校准 → 开 PWM/CH4 → NVIC → 双 ADC 注入
     *      → 开计数器，最后阻塞 ~25 ms 做电流零点校准 ---- */
    Moto_Init();

    /* ---- 5. 驱动使能（板上无独立使能脚，PE7 已在 gpio.c 置高，这里是空操作）---- */
    if (Moto_SamplingReady() != 0u) { Moto_Driver_Enable(); }

    /* ---- 6. 主循环 ---- */
    for (;;)
    {
        VOFA_Poll();        /* 发波形 + 派发下行命令 */
        Ota_Poll();         /* OTA 请求（有请求就复位进 bootloader，不返回） */
        Calib_AutoPoll();   /* 一键自动标定状态机 */

        /* 齿槽标定按 1 ms 推进。算表阶段会多次遍历整张表，
         * 放中断里会把 ADC 和 USART1 一起拖死，所以必须留在主循环。 */
        {
            static uint32_t s_cog_tick = 0u;
            uint32_t now = HAL_GetTick();
            if ((now - s_cog_tick) >= 1u)
            {
                s_cog_tick = now;
                Cog_AutoPoll();
            }
        }

        /* Flash 保存：整页擦写约 25 ms，只能在主循环做 */
        if (Moto_Identify_TakeSaveFlag() != 0u) { (void)Calib_Save(); }
        if (Cog_TakeSaveFlag() != 0u)           { (void)Calib_Save(); }
    }
}
