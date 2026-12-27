/* 有感位置环。控制路径：反馈解圈 → 取目标 → 更新轨迹 → 生成速度 → 保护。
 * 电角度由电流环独立选择。组 11 连续角用度，组 4 兼容旧协议用弧度。
 * 仅控制中断修改本文件私有状态，主循环经 servo.pending 邮箱提交目标。 */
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
} s_position;

/* 停机撤销未执行请求和往返。保留末次故障码及角度供上位机排查。 */
void Moto_Position_Reset(void)
{
    MotoServoState *servo = &M0_Param.servo;
    s_position_divider = 0u;
    s_position.started = 0u;
    Trajectory_Reset(&s_trajectory, 0.0f);
    servo->pending = POS_REQ_NONE;
    servo->auto_run = 0u;
    servo->velocity = servo->accel = 0.0f;
    if (servo->phase < POS_FAULT_FOLLOW) servo->phase = POS_IDLE;
}

static void Pos_StopFault(uint8_t reason)
{
    M0_Param.servo.phase = reason;
    g_stop_reason = reason;
    Moto_Set_State(moto_Stop);
}

/* 使能首拍以测量角为轨迹起点。0x57 可以停机预装，不在此清邮箱。 */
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

/* 改目标保留当前速度、滤波队列和跟随保护计时，连续发令不能延后故障。 */
static void Pos_SetGoal(float goal_deg)
{
    M0_Param.servo.goal = goal_deg;
    s_position.settled_ticks = s_position.dwell_ticks = 0u;
    M0_Param.servo.phase = POS_ACCEL;
}

static void Pos_StartReturnTest(float offset_deg)
{
    M0_Param.servo.auto_run = 1u;
    s_position.home_deg = M0_Param.servo.goal;
    s_position.offset_deg = offset_deg;
    s_position.legs_left = POS_RETURN_LEGS;
    Pos_SetGoal(s_position.home_deg + offset_deg);
}

/* 三次往返共六段，奇数余段返回原目标。最后一次到位后保持原目标。 */
static void Pos_AdvanceReturnTest(void)
{
    if (!M0_Param.servo.auto_run) return;
    if (!s_position.legs_left) {
        Pos_StopFault(POS_FAULT_RANGE);
        return;
    }
    if (++s_position.dwell_ticks < POS_TICKS_MS(500u)) return;
    if (--s_position.legs_left == 0u) {
        M0_Param.servo.auto_run = 0u;
        return;
    }
    Pos_SetGoal(s_position.home_deg +
                ((s_position.legs_left & 1u) ? 0.0f : s_position.offset_deg));
}

/* 相邻两次采样位移必须小于半圈。先检查拟合表与方向，再送机械角低通，
 * 避免无效表污染下一拍历史。补偿不改变原始编码器计数和换相角。 */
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

/* 只消费一条完整请求。单圈以轨迹为起点走最近路径，相对值基于前次目标。
 * 运行条件可能在收包后变化，因此消费时重新验证目标与往返许可。 */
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
    case POS_REQ_RETURN_DEG:
        if (servo->phase != POS_ARRIVED || M0_Param.vofa_grp != VOFA_GRP_SERVO ||
            fabsf(value) < 1.0f || fabsf(value) > 90.0f) return 0u;
        Pos_StartReturnTest(value);
        break;
    default:
        return 0u;
    }
    return fabsf(servo->goal) <= POS_LIMIT_DEG;
}

/* 反馈项只乘轨迹误差，不能直接用终点误差，否则会绕过斜坡。
 * ff 无量纲，乘规划速度得到 RPM，最后对两项之和限速。 */
static void Pos_SpeedReference(void)
{
    const MotoServoState *servo = &M0_Param.servo;
    M0_Param.pos_ref = foc_wrap_2pi(servo->ref / POS_DEG_PER_RAD);
    M0_Param.pos_tgt = foc_wrap_2pi(servo->goal / POS_DEG_PER_RAD);
    M0_Param.pos_err = (servo->ref - servo->meas) / POS_DEG_PER_RAD;
    M0_Param.ang_tgt = M0_Param.pos_ref;
    M0_Param.ang_on = 1u;
    M0_Param.spd_ref = _myClamp(M0_Param.pos_kp * M0_Param.pos_err +
                                servo->ff * servo->velocity,
                                -M0_Param.pos_vmax, M0_Param.pos_vmax);
}

/* 跟随超限优先于堵转。堵转要求同时存在位置误差、低转速和高电流请求。
 * 其判据使用外环 Iq 目标，不是经过阻尼、齿槽补偿后的实测电流。 */
static void Pos_CheckTracking(uint8_t done, float speed_rpm)
{
    MotoServoState *servo = &M0_Param.servo;
    const float error_deg = fabsf(servo->ref - servo->meas);
    const uint8_t stalled = error_deg > POS_STALL_DEG && fabsf(speed_rpm) < POS_STILL_RPM &&
        fabsf(M0_Param.Iq_tgt) >= POS_STALL_IQ_RATIO * M0_Param.spd_iq_max;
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

/* 默认每两拍进入速度环，每十个速度拍进入位置环。停机后跳过余下的 PI。 */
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
