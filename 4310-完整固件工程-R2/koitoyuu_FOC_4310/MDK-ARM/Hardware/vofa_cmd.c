/*============================================================================
 * 文件    vofa_cmd.c    控制命令业务处理
 *
 * 函数索引
 *   Vofa_AbortBgTasks()                中止后台试验或标定
 *   Vofa_Stop()                        停止控制并处理后台任务
 *   Vofa_Status()                      组装状态查询结果
 *   Vofa_CmdDispatch()                 按命令号检查条件并执行动作
 ============================================================================*/

#include "vofa.h"
#include "moto_damping.h"
#include "moto_trace.h"

#include "Moto.h"               /* M0_Param / Moto_Set_State / Moto_Set_Mode */
#include "Moto_Task.h"          /* Moto_Calib_Restart / Moto_OpenLoop_Reset */
#include "Calib.h"              /* 校准存取 / 一键标定 */
#include "SMO.h"                /* SMO 电感在线设置 */
#include "Stspin32G4.h"         /* 0x60 读 STATUS / 0x61 停机后显式清故障 */

#include <math.h>               /* fabsf */

/* ============================================================================
 *  下行命令派发（业务层）
 *
 *  只做"命令号 → 动作"的映射，不关心命令从串口还是 USB 来、怎么解析的。
 *  在 main 主循环里由 VOFA_Poll() 调用，不在中断里做业务。
 * ==========================================================================*/
/* 中止所有后台自动流程（切模式 / 停止 / 急停前调用，防止后台状态机稍后抢回控制权自启动） */
/* 函数名  Vofa_AbortBgTasks()    功能  中止后台试验或标定 */
static void Vofa_AbortBgTasks(void)
{
    Moto_Set_State(moto_Stop);
    Calib_AutoAbort();
    Cog_Abort();
    Moto_Identify_Abort();
}

/* 主循环独占。急停后须显式选择空闲，才能重新选模式并启动。 */
static uint8_t s_estop;
#include "tune.inc"
#include "speed_fit.inc"
#include "servo_cmd.inc"
#include "comp_config.inc"
#include "bench_cmd.inc"
#include "mit_cmd.inc"

/* 函数名  Vofa_Stop()    功能  停止控制并处理后台任务 */
static void Vofa_Stop(uint8_t reason)
{
    g_stop_reason = reason;
    Vofa_AbortBgTasks();
    M0_Param.servo.pending = POS_REQ_NONE;
    M0_Param.if_target_rpm = 0.0f;
    M0_Param.ol_w = 0.0f;
    M0_Param.Id_tgt = M0_Param.Iq_tgt = 0.0f;
    M0_Param.spd_target_rpm = M0_Param.spd_integ = 0.0f;
    M0_Param.pos_err = 0.0f;
    /* 待机重复停止也撤销旧角度源，运行中停机的窗口清理由 Moto_Set_State 完成。 */
    if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
    {
        M0_Param.cur_ang_src = CUR_ANG_OL;
    }
    SMO_Reset();
}

/***********************************************************
 * 函数名  Vofa_SetSensorlessTarget()
 * @brief  在角度源切换前后同步 I/F 和无感速度目标
 * @param  target_rpm 为已通过对应命令范围检查的机械转速，单位 rpm。
 ***********************************************************/
static void Vofa_SetSensorlessTarget(float target_rpm)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    /* 两种转速命令必须执行同一限制，拒绝时保留原目标，组 6 CH3 报 42。 */
    if (!isfinite(target_rpm) || fabsf(target_rpm) > SL_TARGET_MAX_RPM)
    {
        VOFA_CalibResult = 42u;
        __set_PRIMASK(mask);
        return;
    }
    M0_Param.if_target_rpm = target_rpm;
    if (M0_Param.cur_ang_src == CUR_ANG_SMO) { M0_Param.spd_target_rpm = target_rpm; }
    __set_PRIMASK(mask);
}

/* 仅在收到带序号的查询时插入一行，不改变 12 通道波形。 */
/* 函数名  Vofa_Status()    功能  组装状态查询结果 */
static void Vofa_Status(float v, uint8_t detail)
{
#if COMM_EN_USB
    /* 上限 7 + 13*(10+1) 字节，不在中断内做除法、格式化或 USB 传输。 */
    uint8_t msg[152] = "\n@4310,";
    uint8_t n = 7u, i, count = detail ? 13u : 3u;
    uint32_t fields[13], mask;
    if (!(v >= 1.0f && v <= 999999.0f)) { return; }
    fields[0] = (uint32_t)v;
    if ((float)fields[0] != v) { return; }

    mask = __get_PRIMASK();
    __disable_irq();
    fields[1] = (uint8_t)M0_Param.Mode;
    fields[2] = (uint8_t)M0_Param.State;
    if (detail)
    {
        fields[3] = Moto_HardwareFlags() | (s_estop ? 4096u : 0u);
        fields[4] = g_init_step;
        fields[5] = Stspin_ErrorStep;
        fields[6] = Stspin_Powmng;
        fields[7] = Stspin_AfterStatus;
        fields[8] = g_stop_reason;
        fields[9] = M0_Param.vofa_grp;
        fields[10] = g_adc_sequences;
        fields[11] = HAL_GetTick();
        fields[12] = ADC_Get_VBUS();
    }
    __set_PRIMASK(mask);
    for (i = 0u; i < count; ++i)
    {
        uint32_t div = 1000000000u;
        if (i != 0u) { msg[n++] = ','; }
        while (div > 1u && div > fields[i]) { div /= 10u; }
        for (; div != 0u; div /= 10u)
        {
            msg[n++] = (uint8_t)('0' + fields[i] / div);
            fields[i] %= div;
        }
    }
    msg[n++] = '\n';
    (void)CommUsb_Tx(msg, n);
#else
    (void)v;
    (void)detail;
#endif
}

/* 函数名  Vofa_CmdDispatch()    功能  按命令号检查条件并执行动作 */
void Vofa_CmdDispatch(uint8_t cmd_id, float v)
{
    /* 事务不允许夹杂其他命令。停止、急停与只读应答仍走原路径。 */
    if (cmd_id < CMD_MIT_BEGIN || cmd_id > CMD_MIT_COMMIT) { s_mit_rx.next = 0u; }
    if (cmd_id == CMD_TRACE_READ)
    {
        uint32_t words[13] = {0};
        if (v >= 256.0f && v <= 16777215.0f && (float)(uint32_t)v == v)
        {
            words[0] = (uint32_t)v >> 8;
            words[1] = 253u;
            words[2] = (uint32_t)v & 255u;
            if (words[2] == 205u) { Mit_Status(words); Reply_Words(words); return; }
            if (words[2] == 203u) { Comp_Status(words); Reply_Words(words); return; }
            if (words[2] == 204u) { Bench_Status(words); Reply_Words(words); return; }
            if (words[2] == 202u) { Servo_Status(words); Reply_Words(words); }
            else if (words[2] == 198u) { Fit_Health(words); Reply_Words(words); }
            else if (words[2] == 200u || words[2] == 201u) { Fit_TestReply(words); Reply_Words(words); }
            else if (words[2] == 199u) { Fit_CogStatus(words); Reply_Words(words); }
            else if (words[2] >= 194u && words[2] <= 197u) { Fit_Status(words); Reply_Words(words); }
            else if (Trace_Page(words[2], words)) Reply_Words(words);
        }
        return;
    }
    /* MIT 运行期间屏蔽旧调参和运动命令，允许查询、停机、急停和退出至空闲。 */
    if (M0_Param.Mode == MIT_Mode && M0_Param.State == moto_Start &&
        (cmd_id < CMD_MIT_BEGIN || cmd_id > CMD_MIT_COMMIT) &&
        cmd_id != CMD_STOP && cmd_id != CMD_EMERGENCY && cmd_id != CMD_IDLE &&
        cmd_id != CMD_STATUS_QUERY && cmd_id != CMD_HW_QUERY && cmd_id != CMD_DIAG_QUERY &&
        cmd_id != CMD_VOFA_GRP) { return; }
    if (cmd_id>=0xc2 && cmd_id<=0xc9) { Comp_Command(cmd_id,v); return; }
    if (comp_next && cmd_id!=CMD_HW_QUERY && cmd_id!=CMD_STATUS_QUERY && cmd_id!=CMD_DIAG_QUERY) {
        comp_next=0; comp_code=2;
    }
    if (cmd_id == 0xc1) { Fit_TestStart(v); return; }
    if (cmd_id == 0xc0) { Fit_CogSet(v); return; }
    if ((cmd_id >= 0xb0 && cmd_id <= 0xbf) || cmd_id == 0x7e || cmd_id == 0x7f) { Fit_Command(cmd_id,v); return; }
    fit_next=0;
    if (Tune_Dispatch(cmd_id, v)) { return; }
    if (cmd_id == CMD_STATUS_QUERY || cmd_id == CMD_HW_QUERY)
    {
        Vofa_Status(v, (uint8_t)(cmd_id == CMD_HW_QUERY));
        return;
    }
    if (cmd_id == CMD_DIAG_QUERY)
    {
        /* 纯只读详细诊断请求，即使急停或校准中也可查询 */
        VOFA_DiagReq = 1u;
        return;
    }
    if (cmd_id == CMD_STOP || cmd_id == CMD_EMERGENCY)
    {
        if (cmd_id == CMD_EMERGENCY) { s_estop = 1u; }
        Vofa_Stop(s_estop ? 2u : 1u);
        return;
    }
    if (s_estop && cmd_id != CMD_IDLE && cmd_id != CMD_STSPIN_STAT &&
        cmd_id != CMD_VOFA_GRP && cmd_id != CMD_CLEAR_FAULT)
    {
        return;
    }

    /* 校准期间只接受停止、状态和显示操作。 */
    if (M0_Param.State == moto_Calib && cmd_id != CMD_VOFA_GRP &&
        cmd_id != CMD_STSPIN_STAT && cmd_id != CMD_IDLE)
    {
        return;
    }
    if (cmd_id == CMD_MIT_MODE) { Mit_Configure(v); return; }
    if (cmd_id >= CMD_MIT_BEGIN && cmd_id <= CMD_MIT_COMMIT) { Mit_Command(cmd_id, v); return; }
    if ((cmd_id==CMD_POS_KP || cmd_id==CMD_POS_VMAX) && !Tune_Stopped()) return;
    if (cmd_id==0xd7 || cmd_id==0xd8) { Bench_Command(cmd_id,v); return; }
    if ((cmd_id>=0xd0 && cmd_id<=0xd6) || cmd_id==0xd9) { Servo_Command(cmd_id,v); return; }
    if ((cmd_id == CMD_ID_TGT || cmd_id == CMD_IQ_TGT) && M0_Param.Mode!=Current_Mode &&
        !(M0_Param.Mode==Speed_Mode && !M0_Param.spd_en)) return;
    if (M0_Param.Mode==Position_Mode && (cmd_id==CMD_SPD_EN || cmd_id==CMD_OL_RPM)) return;
    if (cmd_id == 0xa0u) {
        /* 仅显式触发一次，保持模式、使能状态和基础转速不变。 */
        if(v==0.0f){M0_Param.sweep_tick=0; M0_Param.sweep_stable=0;return;}
        if(v==23089.0f && !M0_Param.sweep_tick && M0_Param.sweep_stable >= SWEEP_STABLE_TICKS &&
           M0_Param.State==moto_Start && M0_Param.Mode==Speed_Mode && M0_Param.spd_en &&
           M0_Param.spd_target_rpm == SWEEP_BASE_RPM && M0_Param.vofa_grp==VOFA_GRP_SPD &&
           !Vofa_ProtoStopPending() && Enc_IsHealthy() && !M0_Param.cog_en &&
           M0_Param.cur_ang_src==CUR_ANG_ENC && !M0_Param.cog_cal && !M0_Param.ang_on){
            M0_Param.sweep_tick=1;
        }
        return;
    }
    if (cmd_id == CMD_CALIB || cmd_id == CMD_COG_CAL ||
        cmd_id == CMD_CALIB_AUTO || cmd_id == CMD_IDENTIFY)
    {
        if (M0_Param.State != moto_Stop || Cog_AutoBusy() || Calib_AutoBusy())
        {
            VOFA_CalibResult = 5u;
            return;
        }
        if (cmd_id != CMD_CALIB && (!Moto_CurrentOffsetReady() || !Enc_IsHealthy()))
        {
            VOFA_CalibResult = 4u;
            return;
        }
    }
    switch (cmd_id)
    {
        /**** ---------- 状态控制（不带参数）---------- ****/
        case CMD_START:                             /* 0x01 启动 */
            {
                uint8_t need_enc = (uint8_t)(M0_Param.Mode == Speed_Mode ||
                    M0_Param.Mode == Position_Mode || M0_Param.Mode == MIT_Mode ||
                    (M0_Param.Mode == Current_Mode && M0_Param.cur_ang_src == CUR_ANG_ENC));
                if (M0_Param.State != moto_Stop || M0_Param.Mode == IDLE_Mode ||
                    M0_Param.Mode == Identify_Mode || !Moto_CurrentOffsetReady() ||
                    Calib_AutoBusy() || Cog_AutoBusy())
                {
                    VOFA_CalibResult = 5u;
                    break;
                }
                if (need_enc && !Enc_IsHealthy())
                {
                    VOFA_CalibResult = 4u;
                    break;
                }
                if (need_enc && !M0_Param.calib_ok)
                {
                    VOFA_CalibResult = 3u;
                    break;
                }

                if (M0_Param.Mode == MIT_Mode && !Mit_Arm()) { break; }
                /* 先锚定目标角，再置 moto_Start，避免 20 kHz ISR 在启动首拍读到旧位置猛拉 */
                if (M0_Param.Mode == Speed_Mode)
                {
                    M0_Param.ang_tgt = Enc_MechRadDir(M0_Param.enc_dir);
                }
                if (M0_Param.Mode == Position_Mode)
                {
                    M0_Param.pos_ref = Enc_MechRadDir(M0_Param.enc_dir);
                    if (!M0_Param.servo.pending) M0_Param.pos_tgt=M0_Param.pos_ref;
                    M0_Param.servo.phase=0;
                }
                Moto_Set_State(moto_Start);
            }
            break;

        case CMD_IDLE:                              /* 0x03 切空闲 */
            Vofa_AbortBgTasks();
            Moto_Set_Mode(IDLE_Mode);
            s_estop = 0u;
            break;

        case CMD_OPENLOOP:                          /* 0x04 切开环模式 */
            Vofa_AbortBgTasks();
            Moto_Set_Mode(Openloop_Mode);
            Moto_OpenLoop_Reset();      /* 切开环 = 从 ALIGN 重新开始 */
            break;

        case CMD_CALIB:                             /* 0x05 重新零点校准（25 ms）*/
            g_stop_reason = 6u;   /* 0x05 校准完成后会自动停 */
            Moto_Calib_Restart();
            break;

        case CMD_OL_RESET:                          /* 0x06 复位开环流程 */
            if (M0_Param.State == moto_Start &&
                (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)) { break; }
            Moto_OpenLoop_Reset();
            break;

        case CMD_CURRENT:                           /* 0x07 切电流环模式 */
            /* 硬拦截：没有有效校准就不许进电流环。 */
            if (M0_Param.calib_ok == 0u)
            {
                Vofa_Stop(4u);
                Moto_Set_Mode(IDLE_Mode);
                VOFA_CalibResult = 3u;              /* 3 = 被拒绝：没有校准数据 */
                break;                              /* 不切模式、不启动 */
            }

            Vofa_AbortBgTasks();
            Moto_Current_Reset();                   /* 清积分 + 清目标斜坡 */

            if (M0_Param.Mode == SL_Speed_Mode || M0_Param.Mode == IF_Mode ||
                M0_Param.cur_ang_src == CUR_ANG_SMO)
            {
                M0_Param.cur_ang_src = CUR_ANG_ENC;
            }
            if (M0_Param.cur_ang_src == CUR_ANG_OL)
            {
                /* I/F 模式：角度是自己积分的，必须从 ALIGN 重新开始 */
                Moto_OpenLoop_Reset();
            }

            /* 目标先清 0 —— 免得上一轮残留的 Id_tgt/Iq_tgt 一进模式就冲出去。
             * 要用的时候再发 0x20 / 0x21 慢慢加上去。 */
            M0_Param.Id_tgt = 0.0f;
            M0_Param.Iq_tgt = 0.0f;

            Moto_Set_Mode(Current_Mode);
            break;

        /**** ---------- 开环参数（带 float）---------- ****/
        case CMD_OL_FREQ:                           /* 0x10 目标电频率 Hz（负 = 反转）*/
            M0_Param.ol_f_e_hz = _myClamp(v, -500.0f, 500.0f);
            break;

        case CMD_OL_ACCEL:                          /* 0x11 升频斜率 Hz/s */
            M0_Param.ol_accel_hz_s = _myClamp(v, 0.1f, 200.0f);
            break;

        case CMD_OL_ALIGN_I:                        /* 0x12 对齐电流 A */
            if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
                M0_Param.if_align = _myClamp(v, 0.0f, 0.5f);
            else M0_Param.ol_align_i_a = _myClamp(v, 0.0f, 1.0f);
            break;

        case CMD_OL_BOOST_V:                        /* 0x13 V/F 低频补偿电压 V */
            M0_Param.ol_boost_v = _myClamp(v, 0.0f, 4.0f);
            break;

        case CMD_OL_KVF:                            /* 0x14 V/F 斜率 V/Hz */
            M0_Param.ol_kvf = _myClamp(v, 0.0f, 0.5f);
            break;

        case CMD_OL_RPM:
            /* 有感速度模式用 spd_target_rpm，I/F 与 SMO 使用同一个有符号目标。 */
            if (M0_Param.Mode == Speed_Mode)
            {
                /*钳位 ±500 → ±1500。
                 * 4310 空载能到 1000+，500 的钳位会让人以为"上不去"。 */
                M0_Param.spd_target_rpm = _myClamp(v, -1500.0f, 1500.0f);
                g_sl_spd_ref = g_enc.rpm * M0_Param.enc_dir;   /* 斜坡从当前转速起 */
                break;
            }
            if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
            {
                Vofa_SetSensorlessTarget(v);
                break;
            }
            /* 直接给转速，内部换算成电频率：  f_e = rpm × 极对数 / 60
             * （14 对极：42.86 rpm ↔ 10 Hz、454 rpm ↔ 106 Hz）
             * 负值就是反转 —— 磁场角度自己往反方向积分，V/f 电压整体取负。 */
            M0_Param.ol_f_e_hz = _myClamp(v * M0_Param.Pole / 60.0f, -500.0f, 500.0f);
            break;

        /**** ---------- 电流目标（给电流环预留）---------- ****/
        case CMD_ID_TGT:                            /* 0x20 Id 目标 A */
            M0_Param.Id_tgt = _myClamp(v, -CUR_TGT_MAX_A, CUR_TGT_MAX_A);
            break;

        case CMD_IQ_TGT:                            /* 0x21 Iq 目标 A */
            M0_Param.Iq_tgt = _myClamp(v, -CUR_TGT_MAX_A, CUR_TGT_MAX_A);
            break;

        case CMD_SPD_MODE:                          /* 0x08 切速度环模式（统一走 Moto_Set_Mode：切模式必失能） */
            if (M0_Param.calib_ok == 0u)
            {
                Vofa_Stop(4u);
                Moto_Set_Mode(IDLE_Mode);
                VOFA_CalibResult = 3u;
                break;
            }
            Vofa_AbortBgTasks();
            M0_Param.spd_target_rpm = 0.0f;         /* 清残留转速目标，防 0x01 使能后自启动 */
            Moto_Set_Mode(Speed_Mode);              /* 强制失能 + 清外环 + 归位 CUR_ANG_ENC + 钉 ang_tgt */
            Moto_Current_Reset();                   /* 清电流环积分/斜坡 */
            M0_Param.spd_en = 1u;
            break;

        case CMD_SPD_EN:                            /* 0x32 力矩/速度外环切换 */
        {
            const uint8_t enabled = (uint8_t)(v >= 0.5f);
            /* 切换子模式也要先失能，避免将速度环最后一拍电流当作手动力矩。
             * 重复命令无副作用。无感、位置和后台试验均不能借此清掉积分。 */
            if (M0_Param.Mode != Speed_Mode || M0_Param.cur_ang_src != CUR_ANG_ENC ||
                M0_Param.spd_en == enabled || Calib_AutoBusy() || Cog_AutoBusy() ||
                M0_Param.cog_cal || (v != 0.0f && v != 1.0f)) { break; }
            Vofa_Stop(4u);
            Moto_Current_Reset();
            M0_Param.spd_en = enabled;
            break;
        }

        case CMD_SPD_KP:                            /* 0x46 速度环 P：A/rpm */
            M0_Param.spd_kp = _myClamp(v, 0.0f, 1.0f);
            break;

        case CMD_SPD_KI:                            /* 0x47 速度环 I：A/(rpm·s) */
            M0_Param.spd_ki = _myClamp(v, 0.0f, 5.0f);
            M0_Param.spd_integ = 0.0f;
            break;

        case CMD_CUR_KP:                            /* 0x40 电流环 Kp V/A */
            /* ⚠ 不建议硬调这个 —— Kp 和 Ki 都是"带宽"的函数，改一个另一个也得跟着动。
             * 优先用 0x44（给带宽），让内部一次算好两个系数。
             * 这里留着是为了"只想动一个"的场合（比如确认是不是 Kp 引起的振荡）。 */
            M0_Param.cur_kp = _myClamp(v, 0.0f, 200.0f);
            if (M0_Param.Ls > 1.0e-5f)
            {
                M0_Param.cur_bw = _myClamp(M0_Param.cur_kp / (_2PI * M0_Param.Ls),
                                           CUR_BW_MIN_HZ, CUR_BW_MAX_HZ);
            }
            Moto_Current_ClearInteg();              /* 旧积分配新 Kp 会抖一下 */
            break;

        case CMD_CUR_KI:                            /* 0x41 电流环 Ki V/A（增量）*/
            /* 存的是 Ki×Ts（默认 800 Hz 时 = 2π×800×5.23×50µs ≈ 1.314；
             * 500 Hz 时约 0.822）。
             * ⚠ 别按 16810 这种"每秒"的量纲发进来 —— 会被钳到 50。 */
            M0_Param.cur_ki = _myClamp(v, 0.0f, 50.0f);
            Moto_Current_ClearInteg();
            break;

        case CMD_CUR_ANG:                           /* 0x42 角度源 */
            if (M0_Param.State != moto_Stop || Calib_AutoBusy() || Cog_AutoBusy() ||
                (M0_Param.Mode != Current_Mode && M0_Param.Mode != IDLE_Mode)) { break; }
            M0_Param.cur_ang_src = (v >= 0.5f) ? CUR_ANG_ENC : CUR_ANG_OL;
            Moto_Current_Reset();                   /* 换角度源必须清积分 */
            if (M0_Param.cur_ang_src == CUR_ANG_OL)
            {
                Moto_OpenLoop_Reset();              /* I/F 要从 ALIGN 重来 */
            }
            break;

        case CMD_CUR_RESET:                         /* 0x43 只清电流环积分 */
            /* 更新参数后清积分，保留当前 Iq 目标。 */
            Moto_Current_ClearInteg();
            break;

        case CMD_CUR_BW:                            /* 0x44 电流环带宽 Hz */
            /* 推荐用这个调 —— 给一个带宽，内部按 Kp = 2π·fc·L、Ki = 2π·fc·R */
            Moto_Current_SetBandwidth(v);
            Moto_Current_ClearInteg();
            break;

        case CMD_ENC_EN:                            /* 0x30 编码器使能 */
            if (M0_Param.State == moto_Stop && !Cog_AutoBusy() && !Calib_AutoBusy())
            {
                Enc_SetEnabled((v >= 0.5f) ? 1u : 0u);
            }
            break;

        case CMD_VOFA_GRP:                          /* 0x31 切显示组：0~13 */
        {
            uint8_t g = (uint8_t)(_myClamp(v, 0.0f, (float)VOFA_GRP_HANDOFF) + 0.5f);
            M0_Param.vofa_grp = g;
            break;
        }

        case CMD_ENC_WIN:                           /* 0x33 转速低通截止频率 Hz */
            if (v >= 1.0f) { Enc_SetLpfFc(v); }
            break;

        case CMD_ANG_KP:                            /* 0x34 角度环 P */
            /* 加（仿 QDrive LowSpeedCtrl） */
            if (v < 0.5f)
            {
                M0_Param.ang_en = 0u;
                M0_Param.ang_kp = 0.0f;
                M0_Param.ang_tgt = Enc_MechRadDir(M0_Param.enc_dir);
            }
            else
            {
                M0_Param.ang_kp = _myClamp(v, 1.0f, 5000.0f);
                M0_Param.ang_en = 1u;
            }
            break;

        case CMD_ANG_TH:                            /* 0x35 角度环启用阈值 rpm */
            /* |用户目标转速| < 这个值 → 走角度环；否则纯速度环。
             * 设大 → 更多转速段靠角度环（更准但响应慢）；
             * 设小 → 只有极低速才用。
             * 默认 30 rpm。发 0 等价于"一直用速度环"。 */
            if (v < 1.0f)      { M0_Param.ang_rpm_th = 0.0f; }
            else               { M0_Param.ang_rpm_th = _myClamp(v, 1.0f, 500.0f); }
            break;

        case CMD_ANG_LIM:                           /* 0x36 角度环输出转速上限 rpm */
            /* 角度误差大时角度环想要很高转速去追，这个值把它按住，
             * 防止"刚切进来/被卡住后松开"时猛冲。默认 300 rpm。 */
            M0_Param.ang_spd_max = _myClamp(v, 5.0f, 2000.0f);
            break;

        case CMD_COG_EN:
            M0_Param.cog_test_ticks = 0u;
            if (v == 0.0f) M0_Param.cog_en = 0u;
#if COG_ENABLE
            else if (v == 1.0f && Cog_IsValid() && !Cog_AutoBusy() &&
                     !Calib_AutoBusy() && !M0_Param.cog_cal && M0_Param.calib_ok)
                M0_Param.cog_en = 1u;
#endif
            break;

        case CMD_CUR_DAMPING:
            if ((v == 0.0f || v == 1.0f) && Tune_Stopped())
                (void)Moto_Current_SetDamping((uint8_t)v);
            break;

        case CMD_TRACE_ARM:
            if (v == 0.0f) Trace_Arm(0u);
            else if (v == 1.0f && !Cog_AutoBusy() && !Calib_AutoBusy() &&
                     M0_Param.Mode == Current_Mode && M0_Param.State == moto_Start &&
                     M0_Param.cur_ang_src == CUR_ANG_ENC && !Vofa_ProtoStopPending())
                Trace_Arm(1u);
            break;

        case CMD_COG_CAL:                           /* 0x38 启动齿槽标定。成功时发布保存请求，由主循环处理。 */
            if (v >= 0.5f)
            {
                if ((M0_Param.calib_ok == 0u) || (!Enc_IsHealthy()))
                {
                    VOFA_CogState = 3u;             /* 3 = 没校准 / 编码器被关 */
                }
                else if (Cog_AutoBusy() != 0u)
                {
                    VOFA_CogState = 4u;             /* 4 = 齿槽标定已经在跑（重复按 0x38）*/
                }
                else if (Calib_AutoBusy() != 0u)
                {
                    VOFA_CogState = 5u;             /* 5 = 零点自动标定(0x54)还占着电机 */
                }
                else
                {
                    /* 选择有感连续扫描路径。正反转分别采集，运行时按机械角做保形三次插值。 */
                    VOFA_CogState = 1u;
                    Cog_StartAuto(1u);
                }
            }
            break;

        case CMD_COG_ERASE:                         /* 0x39 擦齿槽表 */
            if (v >= 0.5f)
            {
                Vofa_Stop(3u);
                if (!M0_Param.calib_ok || !Cog_Erase())
                {
                    VOFA_CalibResult = 2u;
                    break;
                }
                M0_Param.cog_en = 0u;
                VOFA_CogState = 0u;
                VOFA_CogAmp = 0.0f;
                VOFA_CalibResult = 1u;
            }
            break;

        case CMD_POS_TGT:                           /* 0x57 位置环目标角 rad */
            /* 0x57 提交单圈目标。必要时切入位置模式，位置任务从命令邮箱取走目标后再规划。 */
            if (!(v > -10000.0f && v < 10000.0f))   /* 拒绝非有限量和超出兼容输入范围的值。 */
            {
                break;
            }
            /* 兼容输入，绝对值大于 2π + 0.01 时按度换算，否则按弧度处理。 */
            if (fabsf(v) > (_2PI + 0.01f))
            {
                v = v * (_PI / 180.0f);
            }
            v = foc_wrap_2pi(v);

            if (M0_Param.Mode != Position_Mode)
            {
                Vofa_AbortBgTasks();
                /* 切换时先锚定当前位置，等停机清理结束再提交目标。 */
                M0_Param.pos_ref = Enc_MechRadDir(M0_Param.enc_dir);
                Moto_Set_Mode(Position_Mode);
            }

            {
                uint32_t mask=__get_PRIMASK();
                __disable_irq();
                if (!Vofa_ProtoStopPending() && !M0_Param.servo.auto_run) {
                    M0_Param.pos_tgt = v;
                    M0_Param.servo.request = v;
                    M0_Param.servo.pending = POS_REQ_SINGLE_RAD;
                }
                __set_PRIMASK(mask);
            }
            break;

        case CMD_POS_MODE:                          /* 0x09 切位置环模式（架构） */
            Vofa_AbortBgTasks();
            M0_Param.pos_ref = Enc_MechRadDir(M0_Param.enc_dir);
            M0_Param.pos_tgt = M0_Param.pos_ref;
            Moto_Set_Mode(Position_Mode);
            break;

        case CMD_POS_EN:                            /* 0x58 位置模式开关（1=进位置模式 0=回速度模式）*/
            Vofa_AbortBgTasks();
            if (v >= 0.5f)
            {
                M0_Param.pos_ref = Enc_MechRadDir(M0_Param.enc_dir);
                M0_Param.pos_tgt = M0_Param.pos_ref;
                Moto_Set_Mode(Position_Mode);
            }
            else
            {
                M0_Param.spd_target_rpm = 0.0f;
                Moto_Set_Mode(Speed_Mode);
                M0_Param.spd_en = 1u;               /* 同步打开速度外环，避免 0x01 后不工作 */
            }
            break;

        case CMD_SMO_EN:                            /* 0x5B 观测器开关 */
        {
            const uint8_t enable = (uint8_t)(v >= 0.5f);
            uint32_t mask = __get_PRIMASK();
            __disable_irq();
            if (enable != M0_Param.smo_en && M0_Param.cur_ang_src != CUR_ANG_SMO)
            {
                if (M0_Param.smo_cal_on) { VOFA_CalibResult = 44u; }
                M0_Param.smo_en = enable;
                M0_Param.smo_cal_on = 0u;
                SMO_Reset();
            }
            __set_PRIMASK(mask);
            break;
        }

        case CMD_SET_DC:                            /* 0x5E 设置母线电压 V */
            /* DC 用于占空比换算。此命令更新控制模型中的母线电压，独立于 ADC 的实时测量值。 */
            if (v > 5.0f && v < 60.0f)
            {
                M0_Param.DC = v;
            }
            break;

        case CMD_ENC_DIR:                           /* 0x5F 方向校准：+1 / −1 / 0=翻转 */
            if (M0_Param.State != moto_Stop || Calib_AutoBusy() || Cog_AutoBusy())
            {
                /* 不停机就拒绝，别让用户在跑的时候手抖按到 */
                break;
            }
            if (v >= 1.5f)
            {
                g_enc_dir_lock = 0u;                /* 解锁，回到自动判定 */
            }
            else if (v >= 0.5f)
            {
                M0_Param.enc_dir = +1.0f;
                g_enc_dir_lock   = 1u;
            }
            else if (v <= -0.5f)
            {
                M0_Param.enc_dir = -1.0f;
                g_enc_dir_lock   = 1u;
            }
            else
            {
                M0_Param.enc_dir = (M0_Param.enc_dir > 0.0f) ? (-1.0f) : (+1.0f);
                g_enc_dir_lock   = 1u;
            }
            break;

        case CMD_STSPIN_STAT:                       /* 0x60 读驱动故障状态 */
            {
                uint8_t st = 0u;
                if (Stspin_ReadReg(STSPIN_REG_STATUS, &st) != HAL_OK)
                {
                    Stspin_LiveStatus = 0xFFu;       /* 0xFF = I2C 读失败（不是真实寄存器值）*/
                }
                else
                {
                    Stspin_LiveStatus = st;          /* 原始字节留一份给调试器 */
                }

                /* 本命令【不再写 VOFA_CalibResult】。 */

                /* 本命令不再自动切显示组，避免把现场踢走 */
            }
            break;

        case CMD_CLEAR_FAULT:
            if (v == 1.0f && !Cog_AutoBusy() && !Calib_AutoBusy() &&
                Moto_ConfirmStopped() && !Vofa_ProtoStopPending())
            {
                VOFA_CalibResult = (Stspin_ClearFault() == HAL_OK) ? 1u : 2u;
            }
            break;

        case CMD_DRIVER_REINIT:
            /* 受控重初始化：必须显式传 1.0，且处于停机、无急停锁存、无后台标定、无挂起停机指令 */
            if (v == 1.0f && !s_estop && M0_Param.State == moto_Stop &&
                !Cog_AutoBusy() && !Calib_AutoBusy() && !M0_Param.smo_cal_on &&
                !Vofa_ProtoStopPending())
            {
                VOFA_ReinitReq = 1u;
            }
            else
            {
                VOFA_CalibResult = 5u;
            }
            break;

        case CMD_IDENTIFY:                          /* 0x5D 启动电阻、电感辨识和编码器对齐*/
            Moto_Identify_Start();
            break;

        case CMD_IF_START:                          /* 0x63 选择 I/F */
        case CMD_SL_SPEED:                          /* 0x66 选择无感速度环 */
            /* 两个入口均在停机状态下准备，显式使能后从开环对齐开始。 */
            Vofa_AbortBgTasks();
            Moto_Set_Mode(cmd_id == CMD_IF_START ? IF_Mode : SL_Speed_Mode);
            Moto_Current_Reset();
            Moto_OpenLoop_Reset();
            Moto_SL_Reset();
            SMO_Reset();
            M0_Param.if_target_rpm = 0.0f;
            M0_Param.spd_target_rpm = 0.0f;
            break;

        case CMD_IF_RPM:                            /* 0x64 I/F 与无感共用机械转速 */
            if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
            {
                Vofa_SetSensorlessTarget(v);
            }
            break;

        case CMD_SL_CLOSE:                          /* 0x67 手动切入 SMO */
        {
            /* 相邻两次采样之间完整发布，禁止主循环与自动切入交叉修改同一组状态。 */
            uint32_t mask = __get_PRIMASK();
            __disable_irq();
            if ((M0_Param.Mode != IF_Mode && M0_Param.Mode != SL_Speed_Mode) ||
                Calib_AutoBusy() || Cog_AutoBusy() || !Moto_SL_Engage())
            {
                VOFA_CalibResult = 31u;
            }
            __set_PRIMASK(mask);
            break;
        }

        case CMD_IF_STOP:                           /* 0x65 退出 I/F 或无感速度环 */
            if (M0_Param.Mode == IF_Mode || M0_Param.Mode == SL_Speed_Mode)
            {
                /* 先停机，再改变角度源，避免中断中误用编码器角运行无感外环。 */
                Vofa_Stop(1u);
                Moto_Set_Mode(IDLE_Mode);
                M0_Param.cur_ang_src = CUR_ANG_ENC;
            }
            break;

        case CMD_IF_IQ:                             /* 0x68 I/F 强拖 q 轴电流 A */
            if ((v >= 0.10f) && (v <= 1.20f))
            {
                M0_Param.if_iq = v;
            }
            break;

        case CMD_IF_ACC:                            /* 0x69 I/F 升频斜率 rpm/s */
            if ((v >= 1.0f) && (v <= 100.0f))
            {
                M0_Param.if_acc_rpm_s = v;
            }
            break;

        case CMD_PLL_KP:                            /* 0x6A PLL 比例增益 Kp */
            if ((v >= 1.0f) && (v <= 500.0f))
            {
                g_smo_pll_kp = v;
            }
            break;

        case CMD_PLL_KI:                            /* 0x6B PLL 积分增益 Ki */
            /* Ki 接受范围 100～30000。组 5 的 CH6 为控制阶段，CH9 为切换相位对齐量。 */
            if ((v >= 100.0f) && (v <= 30000.0f))
            {
                g_smo_pll_ki = v;
            }
            break;

        case CMD_SL_AUTO:                           /* 0x6C 无感自动切换开关 */
            /* 允许按速度和反电势窗口判据自动切换角度源。 */
            M0_Param.sl_auto_en = (v > 0.5f) ? 1u : 0u;
            break;

        case CMD_VOFA_LINK:                         /* 0x6D 上行通道选择 */
            /* 0 选择 UART，1 选择 USB，2 选择双链路。端口可用性由 comm_port.h 决定，默认 USB。 */
            VOFA_SetLink((v > 1.5f) ? VOFA_LINK_BOTH
                       : (v > 0.5f) ? VOFA_LINK_USB
                                    : VOFA_LINK_UART);
            break;

        case CMD_SMO_ZERO:                          /* 0x5C SMO 零偏校准触发 */
        {
            /* 触发和采样共用同一门槛，防止停机或换源后继续写偏置。 */
            uint32_t mask = __get_PRIMASK();
            __disable_irq();
            if (Moto_BiasReady() && !Vofa_ProtoStopPending() && !M0_Param.smo_cal_on)
            {
                M0_Param.smo_cal_cnt = 0u;
                M0_Param.smo_cal_sum = 0.0f;
                M0_Param.smo_cal_on = 1u;
                VOFA_CalibResult = 43u;
            }
            else if (!M0_Param.smo_cal_on) { VOFA_CalibResult = 44u; }
            __set_PRIMASK(mask);
            break;
        }

        case CMD_POS_KP:                            /* 0x59 位置环 P (rpm/rad) */
            M0_Param.pos_kp = _myClamp(v, 10.0f, 5000.0f);
            break;

        case CMD_POS_VMAX:                          /* 0x5A 位置环转速上限 rpm */
            M0_Param.pos_vmax = _myClamp(v, 5.0f, 2000.0f);
            break;

        /* *** ---------- 校准（存 Flash）---------- *** */
        case CMD_CALIB_SAVE:                        /* 0x50 保存校准 */
            Vofa_Stop(3u);
            if (M0_Param.calib_ok && Calib_Save())
            {
                VOFA_CalibResult  = 1u;
            }
            else
            {
                VOFA_CalibResult  = 2u;
            }
            break;

        case CMD_CALIB_ERASE:                       /* 0x51 擦除整张校准页，包括其中的齿槽表。 */
            Vofa_Stop(3u);
            if (Calib_Erase() != 0u)
            {
                M0_Param.calib_ok = 0u;             /* 擦掉了 → 变成"没校准" */
                VOFA_CalibResult  = 1u;
            }
            else
            {
                VOFA_CalibResult  = 2u;
            }
            break;

        case CMD_CALIB_AUTO:                        /* 0x54 一键全自动标定 */
            /* Calib_AutoPoll 在主循环推进。组 6 的 CH3 上报进度 11～18，成功 1，失败 20～24。 */
            Calib_AutoStart();
            break;

        case CMD_SET_THETA_OFF:                     /* 0x56 直接设电角度零点 (rad) */
            /* 开环标定把【负载角 δ】也算进去了（δ = atan(ωL/R)，随转速/摩擦漂移） */
            if (M0_Param.State != moto_Stop || Calib_AutoBusy() || Cog_AutoBusy() ||
                !(v >= -10000.0f && v <= 10000.0f)) { break; }
            M0_Param.theta_off = foc_wrap_2pi(v);
            M0_Param.calib_ok = 1u;  /* 用户明确提供零点，允许后续 0x50 保存 */
            VOFA_CalibResult   = 1u;                /* 操作成功 */
            break;

        default:                                    /* 未知 ID：忽略，不动任何东西 */
            break;
    }
}
