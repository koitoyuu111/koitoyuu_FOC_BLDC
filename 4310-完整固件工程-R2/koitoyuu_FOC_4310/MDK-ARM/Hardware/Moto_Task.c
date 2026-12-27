/*============================================================================
 * 文件    Moto_Task.c    电机任务调度和停机确认
 * 入口    Moto_Handler()
 * 每个 ADC 注入序列完成时调度一次，默认 20 kHz。
 * 各模式负责向内环传递给定。主循环负责命令、标定管理和存储。
 *
 * 函数索引
 *   Moto_Handler()                   优先处理停止请求并分派当前状态和模式
 *   Moto_ConfirmStopped()            等待停机分支和定时器更新事件均已发生
 ============================================================================*/

#include "Moto_Task.h"
#include "Moto_Identify.h"
#include "vofa.h"
#include "moto_mit.inc"


/* 电机参数实例（Moto.h 里 extern 声明） */
struct Moto_Param M0_Param;

/* 编码器方向手动锁定（0 = 自动，1 = 手动）。故意不进 M0_Param，
 * 免得影响 Flash 里 Calib_Data 的字段偏移。 */
uint8_t g_enc_dir_lock = 0u;

/* 无感切入的相位对齐量（rad，电角）：手动或自动切入时写，电流环的 SMO 分支每拍读并衰减 */
float g_sl_align_off = 0.0f;

/* 切入后可选编码器交叉检查的等待拍数 */
uint16_t g_sl_settle = 0u;

/* 无感速度环的目标斜坡当前值（rpm） */
float g_sl_spd_ref = 0.0f;

/* 速度外环分频计数：20 kHz / SPD_LOOP_DIV = 10 kHz。
 * 速度环、位置环、无感环三个模块共用同一个计数器（一次只跑一个模式）。 */
uint8_t g_spd_div = 0u;


/* 仅在实际执行过停机分支后递增，供主循环确认 ADC 中断仍在运行。 */
static volatile uint32_t s_stop_ticks = 0u;

/***********************************************************
 * 函数名  Moto_ConfirmStopped()
 * @brief  等待停机分支和定时器更新事件均已发生
 * @return 停机状态且三个比较值均为零时返回 1，条件不符或超时返回 0。
 * @note   从主循环调用。用于写入前的输出检查，不检测转子是否完全静止。
 ***********************************************************/
uint8_t Moto_ConfirmStopped(void)
{
    uint32_t stamp;
    uint32_t start_ms;

    if ((M0_Param.State != moto_Stop) || (__get_IPSR() != 0u) ||
        (__get_PRIMASK() != 0u) || (Moto_SamplingReady() == 0u))
    {
        return 0u;
    }

    /* CCR 带预装载。清掉旧 UIF 后必须观察到新的更新事件和一次停机中断。 */
    stamp = s_stop_ticks;
    __HAL_TIM_CLEAR_FLAG(&htim1, TIM_FLAG_UPDATE);
    start_ms = HAL_GetTick();
    while ((stamp == s_stop_ticks) || ((TIM1->SR & TIM_SR_UIF) == 0u))
    {
        if ((HAL_GetTick() - start_ms) >= 3u) { return 0u; }
    }
    return (uint8_t)((M0_Param.State == moto_Stop) &&
                     ((TIM1->CCR1 | TIM1->CCR2 | TIM1->CCR3) == 0u));
}

/***********************************************************
 * 函数名  Moto_Handler()
 * @brief  优先处理停止请求并分派当前状态和模式
 * 输出    停机时保持零比较值并更新反馈，校准时采零偏，运行时调用对应模式。
 * @note   停止请求先于本拍模式分派。退出分派后调用一次 Moto_VOFA_Update。
 ***********************************************************/
void Moto_Handler(void)
{
    uint8_t stop = Vofa_ProtoStopPending();
    if ((stop != 0u) && (M0_Param.State != moto_Stop))
    {
        g_stop_reason = (stop == CMD_EMERGENCY) ? 2u : 1u;
        Moto_Set_State(moto_Stop);
    }

    switch (M0_Param.State)
    {
        case moto_Stop:
            /* 三相 CCR=0 为短接制动。只在进入停机时复位控制器，测速始终连续。 */
            PWM_Set_CCR_A(0);
            PWM_Set_CCR_B(0);
            PWM_Set_CCR_C(0);
            s_stop_ticks++;
            Enc_Update();
            Moto_DSP(&M0_Param);
            break;

        case moto_Calib:
            Enc_Update();  /* 保持 DMA 和测速连续，不用校准前的旧帧启动。 */
            Moto_Current_Offset_Calib();
            break;

        case moto_Start:
            switch (M0_Param.Mode)
            {
                case Openloop_Mode: Moto_Open_Loop();      break;
                case Current_Mode:  Moto_Current_Loop();   break;
                case Speed_Mode:    Moto_Speed_Loop();     break;
                case Position_Mode: Moto_Position_Loop();  break;
                case MIT_Mode:      Moto_Mit_Loop();       break;
                case IF_Mode:       /* 强拖与无感共用切换判据，每拍只统计一次。 */
                case SL_Speed_Mode: Moto_SL_Speed_Loop();  break;
                case Identify_Mode: Moto_Identify_Step();  break;
                default:            Moto_Set_State(moto_Stop); break;
            }
            break;

        default:
            Moto_Set_State(moto_Stop);
            break;
    }

    Moto_VOFA_Update();
}
