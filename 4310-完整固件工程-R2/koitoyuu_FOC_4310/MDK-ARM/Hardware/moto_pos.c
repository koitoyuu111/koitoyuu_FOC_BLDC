/*============================================================================
 * 文件    moto_pos.c    位置跟踪、保护与往返试验
 * 入口    Moto_Position_Loop()
 * 每个电流拍进入，默认每 10 个速度拍更新一次位置给定。
 * 规划用连续机械角（度），位置 P 使用弧度误差，速度环接收 RPM。
 *
 * 信号路径  goal（目标）→ 轨迹规划 → ref（本拍参考）→ 跟踪误差 → 位置 P + 速度前馈 → spd_ref。
 * 调试      组 11 的 CH3 为 ref − meas，CH4 为 goal − meas，单位均为度。
 *           轨迹尚未结束时，CH4 很大也可能是正常现象。跟随保护使用 CH3 对应的误差。
 *
 * 函数索引
 *   Moto_Position_Loop()             按两级分频调度位置、速度和电流环
 *   Pos_Step()                       完成一拍位置反馈、指令处理、轨迹推进与保护
 *   Moto_Position_Reset()            撤销位置请求、自动往返和本次轨迹状态
 *   Pos_StopFault()                  记录位置故障并通过统一状态机停机
 *   Pos_Begin()                      以上电后本次使能的首个反馈建立第零圈
 *   Pos_SetGoal()                    在运动中更新连续角目标
 *   Pos_StartReturnTest()            记住原目标并开始第一段往返
 *   Pos_AdvanceReturnTest()          在端点到位后计时并推进下一段
 *   Pos_ReadFeedback()               选择位置补偿并把单圈机械角展开为连续角
 *   Pos_ConsumeRequest()             取出并校验主循环提交的一条位置命令
 *   Pos_SpeedReference()             把轨迹跟随误差与规划速度合成为速度指令
 *   Pos_CheckTracking()              判定跟随超差、疑似堵转、定位超时和到位
 ============================================================================*/

#include "Moto_Task.h"
#include "vofa.h"
#include "moto_trajectory.h"

#define POS_DEG_PER_RAD      (360.0f / _2PI)
#define POS_FOLLOW_DEG       25.0f
#define POS_STALL_DEG        2.0f
#define POS_STALL_IQ_RATIO   0.8f
#define POS_STILL_RPM        2.0f
#define POS_ARRIVAL_DEG      0.2f
#define POS_RETURN_LEGS      6u

static MotoTrajectory s_trajectory;
static uint8_t s_position_divider;
static struct {
    int32_t turns;            /* 使能时为第零圈，按相邻角的跨零方向有符号累加 */
    float previous_rad;
    float home_deg;           /* 往返开始前的目标，不随实际跟随误差漂移 */
    float offset_deg;
    uint16_t settled_ticks;   /* 误差、转速同时合格的连续位置拍数 */
    uint16_t follow_ticks;
    uint16_t stall_ticks;
    uint16_t timeout_ticks;   /* 只在轨迹结束但反馈尚未到位时累计 */
    uint16_t dwell_ticks;     /* 到位后的端点停留时间 */
    uint8_t started;
    uint8_t legs_left;
    uint8_t ff_stage;         /* 0 常规，1 原前馈三次往返，2 临时前馈三次往返 */
} s_position;

/***********************************************************
 * 函数名  Moto_Position_Reset()
 * @brief  撤销位置请求、自动往返和本次轨迹状态
 * 输出    清空待执行指令和规划速度，保留末次角度及故障码供停机诊断。
 ***********************************************************/
void Moto_Position_Reset(void)
{
    MotoServoState *servo = &M0_Param.servo;
    s_position_divider = 0u;
    s_position.started = 0u;
    s_position.ff_stage = 0u;
    Trajectory_Reset(&s_trajectory, 0.0f);
    servo->pending = POS_REQ_NONE;
    servo->auto_run = 0u;
    servo->velocity = servo->accel = 0.0f;
    if (servo->phase < POS_FAULT_FOLLOW) servo->phase = POS_IDLE;
}

/***********************************************************
 * 函数名  Pos_StopFault()
 * @brief  记录位置故障并通过统一状态机停机
 * @param  reason 为 11 跟随超差、12 疑似堵转、13 定位超时或 14 条件异常。
 * 输出    同一原因写入伺服阶段与全局停机码，然后请求 moto_Stop。
 ***********************************************************/
static void Pos_StopFault(uint8_t reason)
{
    M0_Param.servo.phase = reason;
    g_stop_reason = reason;
    Moto_Set_State(moto_Stop);
}

/***********************************************************
 * 函数名  Pos_Begin()
 * @brief  以上电后本次使能的首个反馈建立第零圈
 * @param  angle_rad 为本次滤波后的单圈机械角，单位 rad。
 * 输出    重置圈数、计时和轨迹。初始目标、参考均对齐当前角度。
 * @note   保留停机期间通过 0x57 预装的单圈请求，随后由邮箱处理。
 ***********************************************************/
static void Pos_Begin(float angle_rad)
{
    MotoServoState *servo = &M0_Param.servo;
    s_position.started = 1u;
    s_position.previous_rad = angle_rad;
    s_position.turns = 0;
    s_position.legs_left = 0u;
    s_position.settled_ticks = s_position.timeout_ticks = s_position.dwell_ticks = 0u;
    s_position.stall_ticks = s_position.follow_ticks = 0u;
    Trajectory_Reset(&s_trajectory, angle_rad * POS_DEG_PER_RAD);
    servo->velocity = servo->accel = 0.0f;
    servo->goal = servo->ref = s_trajectory.ref_deg;
    servo->phase = POS_SETTLING;
}

/***********************************************************
 * 函数名  Pos_SetGoal()
 * @brief  在运动中更新连续角目标
 * @param  goal_deg 为本次使能坐标系下的目标，单位度。
 * 输出    清零到位和端点停留计数，保留规划速度、滤波历史及跟随保护计时。
 ***********************************************************/
static void Pos_SetGoal(float goal_deg)
{
    M0_Param.servo.goal = goal_deg;
    s_position.settled_ticks = s_position.dwell_ticks = 0u;
    M0_Param.servo.phase = POS_ACCEL;
}

/***********************************************************
 * 函数名  Pos_StartReturnTest()
 * @brief  记住原目标并开始第一段往返
 * @param  offset_deg 为相对原目标的有符号偏移，单位度。
 * 输出    设定六段行程和首个目标，置位 auto_run。
 * @note   调用前由请求处理函数核对组号、到位状态和偏移范围。
 ***********************************************************/
static void Pos_StartReturnTest(float offset_deg)
{
    M0_Param.servo.auto_run = 1u;
    s_position.home_deg = M0_Param.servo.goal;
    s_position.offset_deg = offset_deg;
    s_position.legs_left = POS_RETURN_LEGS;
    Pos_SetGoal(s_position.home_deg + offset_deg);
}

/***********************************************************
 * 函数名  Pos_AdvanceReturnTest()
 * @brief  在端点到位后计时并推进下一段
 * 输出    每端保持 500 ms，每档六段，最后一档完成后清除自动标志并保持原目标。
 * @note   仅到位状态调用。剩余段数异常时停机。
 ***********************************************************/
static void Pos_AdvanceReturnTest(void)
{
    if (!M0_Param.servo.auto_run) return;
    if (!s_position.legs_left) {
        Pos_StopFault(POS_FAULT_RANGE);
        return;
    }
    if (++s_position.dwell_ticks < POS_TICKS_MS(500u)) return;
    if (--s_position.legs_left == 0u) {
        if (s_position.ff_stage == 1u) {
            s_position.ff_stage = 2u;
            Pos_StartReturnTest(s_position.offset_deg);
        } else {
            s_position.ff_stage = 0u;
            M0_Param.servo.auto_run = 0u;
        }
        return;
    }
    Pos_SetGoal(s_position.home_deg +
                ((s_position.legs_left & 1u) ? 0.0f : s_position.offset_deg));
}

/***********************************************************
 * 函数名  Pos_ReadFeedback()
 * @brief  选择位置补偿并把单圈机械角展开为连续角
 * @param  speed_rpm 为输出指针，写入用于到位与堵转判断的转速。
 * @return 1 表示反馈可用，0 表示拟合条件、数值、行程或自动试验组号异常。
 * @note   跨零按相邻角差超过半圈判定。位置角补偿不改变电流环换相角。
 ***********************************************************/
static uint8_t Pos_ReadFeedback(float *speed_rpm)
{
    MotoServoState *servo = &M0_Param.servo;
    const uint8_t fit = servo->fit;
    float angle_rad, diff_rad;
    if (fit && (!g_enc.fit_ready || g_enc.fit_dir != M0_Param.enc_dir)) return 0u;
    angle_rad = Enc_MechFiltered(MOTO_POSITION_DT_S, M0_Param.enc_dir,
                                 (fit & POS_FIT_ANGLE) ? g_enc.fit_error : 0.0f);
    *speed_rpm = g_enc.rpm * M0_Param.enc_dir;
    if (fit & POS_FIT_SPEED) *speed_rpm -= g_enc.fit_delta;
    if (!isfinite(angle_rad) || !isfinite(*speed_rpm)) return 0u;
    if (!s_position.started) Pos_Begin(angle_rad);
    diff_rad = angle_rad - s_position.previous_rad;
    if (diff_rad > _PI) --s_position.turns;
    if (diff_rad < -_PI) ++s_position.turns;
    s_position.previous_rad = angle_rad;
    servo->meas = (float)s_position.turns * 360.0f + angle_rad * POS_DEG_PER_RAD;
    if (fabsf(servo->meas) > POS_LIMIT_DEG + 30.0f) return 0u;
    return !servo->auto_run || M0_Param.vofa_grp == VOFA_GRP_SERVO;
}

/***********************************************************
 * 函数名  Pos_ConsumeRequest()
 * @brief  取出并校验主循环提交的一条位置命令
 * @return 无待处理命令或接受有效目标时返回 1，拒绝异常请求时返回 0。
 * @note   单圈从轨迹角走最近路径。多圈为绝对度数，相对量叠加到上次目标。
 ***********************************************************/
static uint8_t Pos_ConsumeRequest(void)
{
    MotoServoState *servo = &M0_Param.servo;
    uint8_t request = servo->pending;
    float value;
    if (request == POS_REQ_NONE) return 1u;
    value = servo->request;
    servo->pending = POS_REQ_NONE;
    if (!isfinite(value) || servo->auto_run) return 0u;
    switch (request) {
    case POS_REQ_SINGLE_RAD:
        Pos_SetGoal(servo->ref + foc_wrap_pi(value -
                    foc_wrap_2pi(servo->ref / POS_DEG_PER_RAD)) * POS_DEG_PER_RAD);
        break;
    case POS_REQ_ABS_DEG:
        Pos_SetGoal(value);
        break;
    case POS_REQ_REL_DEG:
        Pos_SetGoal(servo->goal + value);
        break;
    case POS_REQ_FF_PAIR:
    case POS_REQ_RETURN_DEG:
        if (servo->phase != POS_ARRIVED || M0_Param.vofa_grp != VOFA_GRP_SERVO ||
            fabsf(value) < 1.0f || fabsf(value) > 90.0f) return 0u;
        if (request == POS_REQ_FF_PAIR && !(servo->test_ff >= 0.0f && servo->test_ff <= 1.0f))
            return 0u;
        s_position.ff_stage = request == POS_REQ_FF_PAIR ? 1u : 0u;
        Pos_StartReturnTest(value);
        break;
    default:
        return 0u;
    }
    return fabsf(servo->goal) <= POS_LIMIT_DEG;
}

/***********************************************************
 * 函数名  Pos_SpeedReference()
 * @brief  把轨迹跟随误差与规划速度合成为速度指令
 * 输出    更新组 4 的单圈弧度值和位置误差，将限幅结果写入 spd_ref。
 * @note   误差取轨迹减反馈，不能用最终目标替代。前馈系数直接乘规划速度。
 ***********************************************************/
static void Pos_SpeedReference(void)
{
    const MotoServoState *servo = &M0_Param.servo;
    /* 组 4 保留单圈弧度显示。误差必须由连续角先作差再转成 rad，跨零时才不会多出一圈。 */
    M0_Param.pos_ref = foc_wrap_2pi(servo->ref / POS_DEG_PER_RAD);
    M0_Param.pos_tgt = foc_wrap_2pi(servo->goal / POS_DEG_PER_RAD);
    M0_Param.pos_err = (servo->ref - servo->meas) / POS_DEG_PER_RAD;
    M0_Param.ang_tgt = M0_Param.pos_ref;
    M0_Param.ang_on = 1u;
    /* 对照仅替换第二组计算所用的比例，正常 RAM 设置和 Flash 均保持不变。 */
    const float ff = s_position.ff_stage == 2u ? servo->test_ff : servo->ff;
    M0_Param.spd_ref = _myClamp(M0_Param.pos_kp * M0_Param.pos_err +
                                ff * servo->velocity,
                                -M0_Param.pos_vmax, M0_Param.pos_vmax);
}

/***********************************************************
 * 函数名  Pos_CheckTracking()
 * @brief  判定跟随超差、疑似堵转、定位超时和到位
 * @param  done 表示轨迹已结束，speed_rpm 为反馈机械转速。
 * 输出    更新伺服阶段与各保护计数。到位后推进往返，异常时停机。
 * @note   堵转检查外环 Iq 目标。到位还要求位置误差和速度连续合格 50 ms。
 ***********************************************************/
static void Pos_CheckTracking(uint8_t done, float speed_rpm)
{
    MotoServoState *servo = &M0_Param.servo;
    const float error_deg = fabsf(servo->ref - servo->meas);
    const uint8_t stalled = error_deg > POS_STALL_DEG && fabsf(speed_rpm) < POS_STILL_RPM &&
        fabsf(M0_Param.Iq_tgt) >= POS_STALL_IQ_RATIO * M0_Param.spd_iq_max;
    /* 两个计数器只累计连续超限的时间。跟随看轨迹差，疑似堵转还要求低速和高电流目标。 */
    s_position.follow_ticks = error_deg > POS_FOLLOW_DEG ? s_position.follow_ticks + 1u : 0u;
    s_position.stall_ticks = stalled ? s_position.stall_ticks + 1u : 0u;
    if (s_position.follow_ticks >= POS_TICKS_MS(200u)) {
        Pos_StopFault(POS_FAULT_FOLLOW);
        return;
    }
    if (s_position.stall_ticks >= POS_TICKS_MS(300u)) {
        Pos_StopFault(POS_FAULT_STALL);
        return;
    }
    /* 只有规划器走完才计算到位等待时间，长行程的加速、匀速、减速不消耗该时限。 */
    if (!done) {
        if (fabsf(servo->accel) < 0.1f) servo->phase = POS_CRUISE;
        else servo->phase = servo->velocity * servo->accel > 0 ? POS_ACCEL : POS_DECEL;
        s_position.settled_ticks = s_position.timeout_ticks = s_position.dwell_ticks = 0u;
        return;
    }

    /* 轨迹完成后要求连续 50 ms 合格。中途离开误差带时重新确认。 */
    if (error_deg <= POS_ARRIVAL_DEG && fabsf(speed_rpm) <= POS_STILL_RPM) {
        if (s_position.settled_ticks < POS_TICKS_MS(50u)) ++s_position.settled_ticks;
    } else {
        s_position.settled_ticks = 0u;
    }
    if (s_position.settled_ticks < POS_TICKS_MS(50u)) {
        servo->phase = POS_SETTLING;
        s_position.dwell_ticks = 0u;
        if (++s_position.timeout_ticks >= POS_TICKS_MS(2000u)) Pos_StopFault(POS_FAULT_TIMEOUT);
        return;
    }
    s_position.timeout_ticks = 0u;
    servo->phase = POS_ARRIVED;
    Pos_AdvanceReturnTest();
}

/***********************************************************
 * 函数名  Pos_Step()
 * @brief  完成一拍位置反馈、指令处理、轨迹推进与保护
 * 输出    发布轨迹角、速度和加速度，再计算外环给定并判断到位。
 * @note   反馈、命令或轨迹无效时以原因 14 停机，不继续执行后续步骤。
 ***********************************************************/
static void Pos_Step(void)
{
    MotoServoState *servo = &M0_Param.servo;
    float speed_rpm;
    enum TrajectoryResult result;
    if (!Pos_ReadFeedback(&speed_rpm) || !Pos_ConsumeRequest() ||
        !(fabsf(servo->goal) <= POS_LIMIT_DEG) || !isfinite(M0_Param.pos_kp) ||
        !(servo->ff >= 0.0f && servo->ff <= 1.0f)) {
        Pos_StopFault(POS_FAULT_RANGE);
        return;
    }
    result = Trajectory_Step(&s_trajectory, servo->goal, M0_Param.pos_vmax,
                             M0_Param.pos_acc, MOTO_POSITION_DT_S, servo->s_curve);
    if (result == TRAJ_INVALID || fabsf(s_trajectory.ref_deg) > POS_LIMIT_DEG + 0.01f) {
        Pos_StopFault(POS_FAULT_RANGE);
        return;
    }
    servo->velocity = s_trajectory.velocity_rpm;
    servo->accel = s_trajectory.accel_rpm_s;
    servo->ref = s_trajectory.ref_deg;
    Pos_SpeedReference();
    Pos_CheckTracking(result == TRAJ_DONE, speed_rpm);
}

/***********************************************************
 * 函数名  Moto_Position_Loop()
 * @brief  按两级分频调度位置、速度和电流环
 * 输出    位置拍更新 spd_ref，速度拍调用共享 PI，其余拍只执行电流环。
 * @note   位置保护触发停机后跳过本拍余下控制。
 ***********************************************************/
void Moto_Position_Loop(void)
{
    if (++g_spd_div < SPD_LOOP_DIV) {
        Moto_Current_Loop();
        return;
    }
    g_spd_div = 0u;
    if (++s_position_divider >= MOTO_POS_SPEED_DIV) {
        s_position_divider = 0u;
        Pos_Step();
        if (M0_Param.State != moto_Start) return;
    }
    Moto_Speed_PI(M0_Param.spd_ref);
}
