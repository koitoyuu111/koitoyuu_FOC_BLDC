/* ============================================================================
 *  电机任务调度器
 *
 *  这个文件只做一件事：按 State / Mode 把控制权交给对应的环。
 *  各环的实现按功能分在：
 *      moto_current.c   电流环 + 零点校准 + 电角度低通
 *      moto_speed.c     速度环（PI 内核 + 外环）
 *      moto_pos.c       位置环（梯形或 S 曲线、前馈、跟随保护、往返试验）
 *      moto_openloop.c  V/F 开环 + I/F 强拖
 *      moto_sl.c        无感速度环（IF → SMO 闭环 + 自动切换）
 *      encoder.c        编码器（读角 / 测速 / 角度换算）
 *
 *  Moto_Handler() 在 ADC 注入完成中断里被调用，20 kHz（50 µs 一次）。
 *  一拍只调度一个模式，外环负责继续调用内环。主循环处理命令、校准状态、
 *  补偿表生成和 Flash 请求。这里不等待通信、不写 Flash、不遍历全表。
 * ==========================================================================*/

#include "Moto_Task.h"
#include "Moto_Identify.h"
#include "vofa.h"


/* 电机参数实例（Moto.h 里 extern 声明） */
struct Moto_Param M0_Param;

/* 编码器方向手动锁定（0 = 自动，1 = 手动）。故意不进 M0_Param，
 * 免得影响 Flash 里 Calib_Data 的字段偏移。 */
uint8_t g_enc_dir_lock = 0u;

/* 无感切入的相位对齐量（rad，电角）：0x67 写，电流环的 SMO 分支每拍读并衰减 */
float g_sl_align_off = 0.0f;

/* 0x67 切换后的静默期计数（拍） */
uint16_t g_sl_settle = 0u;

/* 无感速度环的目标斜坡当前值（rpm） */
float g_sl_spd_ref = 0.0f;

/* 速度外环分频计数：20 kHz / SPD_LOOP_DIV = 10 kHz。
 * 速度环、位置环、无感环三个模块共用同一个计数器（一次只跑一个模式）。 */
uint8_t g_spd_div = 0u;


/* 仅在实际执行过停机分支后递增，供主循环确认 ADC 中断仍在运行。 */
static volatile uint32_t s_stop_ticks = 0u;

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

/* 先检查停止请求，再读取运行状态。这样即便主循环还在处理其他命令，
 * 已到达的停止/急停也能抢占本拍。最后只发布一次该拍的遥测快照。 */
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
                case IF_Mode:       Moto_IF_Loop();        break;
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
