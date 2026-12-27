/* 有感位置外环，每 1 ms 更新一次。规划和多圈反馈用度，速度用 RPM。
 * 每次使能重新建立第零圈，只有旧版 0x57 允许停机预装单圈目标。 */
#include "Moto_Task.h"
#include "vofa.h"
#include <math.h>

#if (POS_LOOP_DIV % SPD_LOOP_DIV) != 0
#error "位置环分频必须为速度环分频的整数倍"
#endif
#define POS_DIV_OF_SPD (POS_LOOP_DIV / SPD_LOOP_DIV)
#define RAD_DEG (360.0f / _2PI)
#define POS_DT  ((float)POS_LOOP_DIV / Cur_Loop_Fre)
#define DEG_STEP (6.0f * POS_DT)
#define SMOOTH 32u
#define P M0_Param
#define Q M0_Param.servo

static uint8_t s_pos_div;
static float s_pos_v;
/* path 是未平滑的梯形轨迹，ref 是送入位置 P 的轨迹。
 * 两个余量分别补回浮点累加丢失的小量，不能在换向时清零。 */
static struct {
    int32_t turns;
    float path_err, ref_err, previous, path, smooth_v, delay[SMOOTH], home, span;
    uint16_t settled, follow, stall, late, dwell;
    uint8_t index, filled, tail, started, legs;
} plan;

void Moto_Position_Reset(void)
{
    s_pos_div = 0;
    s_pos_v = 0;
    plan.started = 0;
    Q.pending = Q.auto_run = 0;
    Q.velocity = Q.accel = 0;
    if (Q.phase < 11) Q.phase = 0;
}

static void Pos_StopFault(uint8_t reason)
{
    Q.phase = reason;
    g_stop_reason = reason;
    Moto_Set_State(moto_Stop);
}

/* 32 拍速度滑动平均，按增量更新。滤波窗口排空后才允许判定到位。 */
static float Pos_SmoothVelocity(float v)
{
    if (Q.s_curve) {
        /* 按窗口首尾差更新，零输入连续达到窗口长度后清除舍入残差。 */
        float outgoing = plan.filled == SMOOTH ? plan.delay[plan.index] : 0;
        if (plan.filled < SMOOTH) ++plan.filled;
        plan.delay[plan.index] = v;
        plan.index = (plan.index+1u) % SMOOTH;
        plan.smooth_v += (v-outgoing) / (float)SMOOTH;
        plan.tail = v != 0 ? SMOOTH : (plan.tail ? plan.tail-1u : 0u);
        if (!plan.tail) plan.smooth_v = 0;
        v = plan.smooth_v;
    }
    return v;
}

/* 由剩余距离计算离散制动步数。目标越过当前位置时，优先遵守加速度约束。 */
static uint8_t Pos_PlanStep(void)
{
    float dv = P.pos_acc * POS_DT;
    float d = (Q.goal - plan.path) - plan.path_err;
    float distance = fabsf(d) / DEG_STEP;
    unsigned n = (unsigned)(sqrtf(0.25f + 2.0f * distance / dv) + 0.5f);
    float vmax = (n ? distance/(float)n + 0.5f*(float)(n-1u)*dv : 0);
    if (vmax > P.pos_vmax) vmax = P.pos_vmax;
    float v = _myClamp(d < 0 ? -vmax : vmax, s_pos_v-dv, s_pos_v+dv);
    float old = Q.velocity;
    if (fabsf(d - v*DEG_STEP) < 0.00001f && fabsf(v) <= dv+0.0001f)
    {
        plan.path = Q.goal;
        plan.path_err = 0;
    } else {
        float dx = v*DEG_STEP + plan.path_err;
        float next = plan.path + dx;
        plan.path_err = dx-(next-plan.path);
        plan.path = next;
    }
    s_pos_v = v;
    v = Pos_SmoothVelocity(v);
    Q.velocity = v;
    Q.accel = (v-old)/POS_DT;
    float dx = v*DEG_STEP + plan.ref_err;
    float next = Q.ref + dx;
    plan.ref_err = dx-(next-Q.ref);
    Q.ref = next;
    if (!plan.tail && s_pos_v == 0 && plan.path == Q.goal) {
        plan.ref_err = 0;
        Q.ref = Q.goal;
        return 1;
    }
    return 0;
}

/* 锚定本次使能的起点，清除上一轮的到位计数、往返段和滤波历史。 */
static void Pos_Begin(float angle)
{
    plan.started = 1;
    plan.ref_err = plan.path_err = 0;
    plan.previous = angle;
    plan.turns = 0;
    plan.index = plan.filled = plan.tail = plan.legs = 0;
    plan.settled = plan.late = plan.stall = plan.follow = plan.dwell = 0;
    plan.smooth_v = s_pos_v = Q.velocity = Q.accel = 0;
    Q.goal = Q.ref = plan.path = angle * RAD_DEG;
    Q.phase = 4;
}

static void Pos_SetGoal(float goal)
{
    Q.goal = goal;
    plan.settled = plan.dwell = 0;
    Q.phase = 1;
}

/* 仅组 11 已到位时接受往返请求。六段交替目标，共三次往返。 */
static void Pos_StartReturnTest(float offset)
{
    Q.auto_run = 1;
    plan.home = Q.goal;
    plan.span = offset;
    plan.legs = 6;
    Pos_SetGoal(plan.home + offset);
}

/* 每端到位后保持 500 ms，最后一段结束后继续保持原点。 */
static void Pos_AdvanceReturnTest(void)
{
    if (Q.auto_run && ++plan.dwell >= 500u) {
        if (--plan.legs == 0) Q.auto_run = 0;
        else Pos_SetGoal(plan.home + ((plan.legs & 1u) ? 0 : plan.span));
    }
}

/* 先按配置修正机械角和转速，再按跨零方向累计整圈。原始换相角保持独立。 */
static uint8_t Pos_ReadFeedback(float *speed)
{
    float a = Enc_MechFiltered(POS_DT, P.enc_dir, (Q.fit & 2u) ? g_enc.fit_error : 0);
    float rpm = g_enc.rpm * P.enc_dir;
    if (Q.fit && (!g_enc.fit_ready || g_enc.fit_dir != P.enc_dir)) {
        Pos_StopFault(14); return 0;
    }
    if (Q.fit & 1u) rpm -= g_enc.fit_delta;
    if (!plan.started) Pos_Begin(a);
    float diff = a-plan.previous;
    if (diff > _PI) --plan.turns;
    if (diff < -_PI) ++plan.turns;
    plan.previous = a;
    Q.meas = (float)plan.turns*360.0f + a*RAD_DEG;
    if (fabsf(Q.meas) > POS_LIMIT_DEG + 30) { Pos_StopFault(14); return 0; }
    if (Q.auto_run && P.vofa_grp != VOFA_GRP_SERVO) { Pos_StopFault(14); return 0; }
    *speed = rpm;
    return 1;
}

/* 消费主循环提交的单条指令。单圈按最近等效位置，相对值基于上一个目标。 */
static uint8_t Pos_ConsumeRequest(void)
{
    uint8_t request = Q.pending;
    if (request) {
        float value = Q.request;
        Q.pending = 0;
        Q.auto_run = 0;
        if (request == 1) {
            Pos_SetGoal(Q.ref + foc_wrap_pi(value - foc_wrap_2pi(Q.ref/RAD_DEG))*RAD_DEG);
        } else if (request == 2) Pos_SetGoal(value);
        else if (request == 3) Pos_SetGoal(Q.goal+value);
        else if (request == 4 && Q.phase == 5 && P.vofa_grp == VOFA_GRP_SERVO) {
            Pos_StartReturnTest(value);
        }
        if (fabsf(Q.goal) > POS_LIMIT_DEG) { Pos_StopFault(14); return 0; }
    }
    return 1;
}

/* 保留组 4 的单圈弧度字段。反馈项按 RPM/rad 计算，前馈直接使用轨迹速度。 */
static void Pos_SpeedReference(void)
{
    P.pos_ref = foc_wrap_2pi(Q.ref/RAD_DEG);
    P.pos_tgt = foc_wrap_2pi(Q.goal/RAD_DEG);
    P.pos_err = (Q.ref-Q.meas)/RAD_DEG;
    P.ang_tgt = P.pos_ref;
    P.ang_on = 1;
    P.spd_ref = _myClamp(P.pos_kp*P.pos_err + Q.ff*Q.velocity, -P.pos_vmax, P.pos_vmax);
}

/* 跟随保护比较当前轨迹与反馈。只有轨迹结束才开始计定位超时。 */
static void Pos_CheckTracking(uint8_t done, float rpm)
{
    float err = fabsf(Q.ref-Q.meas);
    plan.follow = err>25 ? plan.follow+1u : 0;
    plan.stall = (err>2 && fabsf(rpm)<2 && fabsf(P.Iq_tgt)>=0.8f*P.spd_iq_max)
                 ? plan.stall+1u : 0;
    if (plan.follow >= 200u) { Pos_StopFault(11); return; }
    if (plan.stall >= 300u) { Pos_StopFault(12); return; }
    if (!done) {
        Q.phase = fabsf(Q.accel)<0.1f ? 2 : (Q.velocity*Q.accel>0 ? 1 : 3);
        plan.settled = plan.late = plan.dwell = 0;
        return;
    }
    if (err<=0.2f && fabsf(rpm)<=2) {
        if (plan.settled<50) ++plan.settled;
    } else plan.settled = 0;
    if (plan.settled<50) {
        Q.phase = 4;
        plan.dwell = 0;
        if (++plan.late >= 2000u) Pos_StopFault(13);
        return;
    }
    plan.late = 0;
    Q.phase = 5;
    Pos_AdvanceReturnTest();
}

static void Pos_Step(void)
{
    float rpm;
    if (!Pos_ReadFeedback(&rpm) || !Pos_ConsumeRequest()) return;
    uint8_t done = Pos_PlanStep();
    if (fabsf(Q.ref)>POS_LIMIT_DEG+0.01f) { Pos_StopFault(14); return; }
    Pos_SpeedReference();
    Pos_CheckTracking(done, rpm);
}

/* 每两拍进入速度环，每十个速度拍进入位置环。异常停机后不再执行本拍 PI。 */
void Moto_Position_Loop(void)
{
    if (++g_spd_div < SPD_LOOP_DIV) { Moto_Current_Loop(); return; }
    g_spd_div = 0;
    if (++s_pos_div >= POS_DIV_OF_SPD) {
        s_pos_div = 0;
        Pos_Step();
        if (P.State != moto_Start) return;
    }
    Moto_Speed_PI(P.spd_ref);
}
#undef Q
#undef P
