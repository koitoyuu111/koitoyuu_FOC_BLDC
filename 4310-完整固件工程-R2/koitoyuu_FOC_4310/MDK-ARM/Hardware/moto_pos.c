/* 1 kHz signed planner. Coordinates in degrees, velocities in RPM.
 * Each enable starts in turn zero. Only 0x57 can explicitly preload a target. */
#include "Moto_Task.h"
#include "vofa.h"
#include <math.h>

#if (POS_LOOP_DIV % SPD_LOOP_DIV) != 0
#error "Position period must be a multiple of the speed period"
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

static void fault_stop(uint8_t reason)
{
    Q.phase = reason;
    g_stop_reason = reason;
    Moto_Set_State(moto_Stop);
}

/* Next velocity whose discrete braking distance fits. During a retarget the
 * acceleration constraint wins, even if braking carries us past the goal. */
static uint8_t trajectory(void)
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
    if (Q.s_curve) {
        /* FIR average, bounded jerk <= 2*a/(32 ms), no loop or memset in ISR. */
        float outgoing = plan.filled == SMOOTH ? plan.delay[plan.index] : 0;
        if (plan.filled < SMOOTH) ++plan.filled;
        plan.delay[plan.index] = v;
        plan.index = (plan.index+1u) % SMOOTH;
        plan.smooth_v += (v-outgoing) / (float)SMOOTH;
        plan.tail = v != 0 ? SMOOTH : (plan.tail ? plan.tail-1u : 0u);
        if (!plan.tail) plan.smooth_v = 0;
        v = plan.smooth_v;
    }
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

static void begin_position(float angle)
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

static void target(float goal)
{
    Q.goal = goal;
    /* Publish the wrapped value after the range check. */
    plan.settled = plan.dwell = 0;
    Q.phase = 1;
}

static void position_step(void)
{
    float a = Enc_MechFiltered(POS_DT, P.enc_dir, (Q.fit & 2u) ? g_enc.fit_error : 0);
    float rpm = g_enc.rpm * P.enc_dir;
    if (Q.fit && (!g_enc.fit_ready || g_enc.fit_dir != P.enc_dir)) {
        fault_stop(14); return;
    }
    if (Q.fit & 1u) rpm -= g_enc.fit_delta;
    if (!plan.started) begin_position(a);
    float diff = a-plan.previous;
    if (diff > _PI) --plan.turns;
    if (diff < -_PI) ++plan.turns;
    plan.previous = a;
    Q.meas = (float)plan.turns*360.0f + a*RAD_DEG;
    if (fabsf(Q.meas) > POS_LIMIT_DEG + 30) { fault_stop(14); return; }
    if (Q.auto_run && P.vofa_grp != VOFA_GRP_SERVO) { fault_stop(14); return; }
    uint8_t request = Q.pending;
    if (request) {
        float value = Q.request;
        Q.pending = 0;
        Q.auto_run = 0;
        if (request == 1) {
            /* Nearest equivalent angle to current planned reference. */
            target(Q.ref + foc_wrap_pi(value - foc_wrap_2pi(Q.ref/RAD_DEG))*RAD_DEG);
        } else if (request == 2) target(value);
        else if (request == 3) target(Q.goal+value);
        else if (request == 4 && Q.phase == 5 && P.vofa_grp == VOFA_GRP_SERVO) {
            Q.auto_run = 1;
            plan.home = Q.goal;
            plan.span = value;
            plan.legs = 6;
            target(plan.home + value);
        }
        if (fabsf(Q.goal) > POS_LIMIT_DEG) { fault_stop(14); return; }
    }
    uint8_t done = trajectory();
    if (fabsf(Q.ref)>POS_LIMIT_DEG+0.01f) { fault_stop(14); return; }
    P.pos_ref = foc_wrap_2pi(Q.ref/RAD_DEG);
    P.pos_tgt = foc_wrap_2pi(Q.goal/RAD_DEG);
    P.pos_err = (Q.ref-Q.meas)/RAD_DEG;
    P.ang_tgt = P.pos_ref;
    P.ang_on = 1;
    P.spd_ref = _myClamp(P.pos_kp*P.pos_err + Q.ff*Q.velocity, -P.pos_vmax, P.pos_vmax);
    float err = fabsf(Q.ref-Q.meas);
    /* Never time a normal long move from the final goal. */
    plan.follow = err>25 ? plan.follow+1u : 0;
    plan.stall = (err>2 && fabsf(rpm)<2 && fabsf(P.Iq_tgt)>=0.8f*P.spd_iq_max)
                 ? plan.stall+1u : 0;
    if (plan.follow >= 200u) { fault_stop(11); return; }
    if (plan.stall >= 300u) { fault_stop(12); return; }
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
        if (++plan.late >= 2000u) fault_stop(13);
        return;
    }
    plan.late = 0;
    Q.phase = 5;
    if (Q.auto_run && ++plan.dwell >= 500u) {
        if (--plan.legs == 0) Q.auto_run = 0;
        else target(plan.home + ((plan.legs & 1u) ? 0 : plan.span));
    }
}

void Moto_Position_Loop(void)
{
    if (++g_spd_div < SPD_LOOP_DIV) { Moto_Current_Loop(); return; }
    g_spd_div = 0;
    if (++s_pos_div >= POS_DIV_OF_SPD) {
        s_pos_div = 0;
        position_step();
        if (P.State != moto_Start) return;
    }
    Moto_Speed_PI(P.spd_ref);
}
#undef Q
#undef P
