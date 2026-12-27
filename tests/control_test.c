/* Run via control_test.py. Only the peripheral interfaces and other loops are mocked. */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#define __IO volatile
#define __get_IPSR() 0u
#define __get_PRIMASK() 0u
static struct { uint32_t CCR1, CCR2, CCR3, SR; } timer;
static struct { uint32_t ISR, JDR1; } master, slave;
static struct { uint32_t BSRR, BRR; } probe;
#define TIM1 (&timer)
#define TIM_SR_UIF 1u
#define TIM_FLAG_UPDATE TIM_SR_UIF
#define __HAL_TIM_CLEAR_FLAG(htim, flags) (TIM1->SR &= ~(flags))
#define ADC1 (&master)
#define ADC2 (&slave)
volatile uint32_t g_adc_sequences;
#define ADC_ISR_JEOC 1u
#define ADC_ISR_JEOS 2u
#define GPIOC (&probe)
#define GPIO_PIN_13 (1u << 13)
uint32_t HAL_GetTick(void);

#include "Moto_Task.c"
#include "moto_current.c"
#include "moto_pos.c"
#include "control_functions.inc"

static uint8_t pending, ready, healthy, clock_events;
static unsigned samples;
volatile uint8_t g_stop_reason;
Enc_Data_t g_enc;
SMO_t SMO;
uint8_t Vofa_ProtoStopPending(void) { return pending; }
uint8_t Moto_SamplingReady(void) { return ready; }
uint8_t Enc_IsHealthy(void) { return healthy; }
void Enc_MechFiltered_Reset(void) {}
void Enc_Update(void) { samples++; }
float Enc_Theta(float a, float b, float c) { return 0.0f; }
void SMO_Init(void) {}
void SMO_Update(float a, float b, float c, float d, float t) {}
float Cog_Comp(void) { return 0.5f; }
void Moto_DSP(struct Moto_Param *m) {}
static unsigned pwm_updates;
void Moto_upDate(struct Moto_Param *m) { ++pwm_updates; }
void Moto_VOFA_Update(void) {}
void Moto_OpenLoop_Stage(float a, float b) {}
void Moto_OpenLoop_Angle(float t) {}
void Moto_Open_Loop(void) {}
void Moto_Speed_Loop(void) {}
float Enc_MechRadDir(float d) { return 1.0f; }
static float fake_pos=1;
float Enc_MechFiltered(float t, float d,float offset) { return fake_pos-offset; }
void Moto_Speed_PI(float target) {}
void Moto_IF_Loop(void) {}
void Moto_SL_Speed_Loop(void) {}
void Moto_Identify_Step(void) {}

uint32_t HAL_GetTick(void)
{
    static uint32_t now;
    if (clock_events & 1u) { Moto_Handler(); }
    if (clock_events & 2u) { TIM1->SR |= TIM_SR_UIF; }
    return now++;
}

static void tick(unsigned count)
{
    while (count--) { Moto_Handler(); }
}

void SMO_SetParams(float rs,float ls){}
int main(void)
{
    assert(!isfinite(_my_sinf(INFINITY)) && !isfinite(_my_cosf(NAN)));
    assert(isfinite(_my_sinf(1.0e30f)));
    for (int i = -4096; i <= 4096; ++i) {
        const float angle_rad = (float)i * 0.002f;
        assert(fabsf(_my_sinf(angle_rad) - sinf(angle_rad)) < 0.00001f);
        assert(fabsf(_my_cosf(angle_rad) - cosf(angle_rad)) < 0.00001f);
    }
    Moto_Calib_Restart();
    assert(M0_Param.State == moto_Stop && !Moto_CurrentOffsetReady());
    ready = 1;
    ADC1->ISR = ADC_ISR_JEOC;
    ADC1_2_IRQHandler();
    assert(!samples);
    ADC1->ISR = ADC_ISR_JEOC | ADC_ISR_JEOS;
    ADC1_2_IRQHandler();
    assert(samples == 1);

    ADC1->JDR1 = 2048;
    ADC2->JDR1 = 2047;
    Moto_Calib_Restart();
    tick(250);
    Moto_Set_State(moto_Start);
    assert(M0_Param.State == moto_Calib);
    pending = CMD_STOP;
    tick(1);
    assert(M0_Param.State == moto_Stop && !Moto_CurrentOffsetReady());
    pending = 0;
    Moto_Calib_Restart();
    tick(499);
    assert(!Moto_CurrentOffsetReady() && M0_Param.State == moto_Calib);
    tick(1);
    assert(Moto_CurrentOffsetReady() && M0_Param.State == moto_Stop);
    assert(M0_Param.ADC_offet_Ia == 2048 && M0_Param.ADC_offet_Ib == 2047);
    assert(samples == 752);

    /* No Flash write unless both a new stop ISR and PWM update are observed. */
    for (clock_events = 0; clock_events < 4; ++clock_events)
    {
        TIM1->SR = TIM_SR_UIF;
        assert(Moto_ConfirmStopped() == (clock_events == 3));
    }
    M0_Param.Mode = Speed_Mode;
    M0_Param.calib_ok = 1;
    M0_Param.cur_ang_src = CUR_ANG_ENC;
    M0_Param.Ts = 1.0f / Cur_Loop_Fre;
    M0_Param.DC = 24.0f;
    M0_Param.cur_kp = 1.0f;
    M0_Param.Rs = 1.0f;
    M0_Param.cog_en = 1;
    M0_Param.Id_tgt = 1.5f;
    M0_Param.Iq_tgt = 1.5f;
    healthy = 1;
    Moto_Set_State(moto_Start);
    assert(M0_Param.State == moto_Start && !Moto_ConfirmStopped());
    Moto_Current_Loop();
    for(int i=1;i<200;i++) Moto_Current_Loop();
    /* d:q = 1.5:2 after compensation. Reference vector clamps to (0.9, 1.2), w=0 so PI only. */
    assert(fabsf(M0_Param.Ud - 0.9f) < 1.0e-5f);
    assert(fabsf(M0_Param.Uq - 1.2f) < 1.0e-5f);
    for(int rpm=-800;rpm<=800;rpm+=5) {
        g_enc.rpm = rpm;
        Moto_Current_Loop();
        assert(fabsf(M0_Param.cog_comp - 0.5f)<1e-5f);
    }
    M0_Param.cog_en=0;
    for(int i=0;i<200;i++) Moto_Current_Loop();
    assert(M0_Param.cog_comp==0);
    M0_Param.cog_en=1;
    for(int i=0;i<100;i++) Moto_Current_Loop();
    assert(fabsf(M0_Param.cog_comp - 0.25f)<1e-5f);
    g_enc.rpm = 0.0f;
    healthy = 0;
    Moto_Current_Loop();
    assert(M0_Param.State == moto_Stop && g_stop_reason == 8);
    healthy = 1;
    Moto_Set_State(moto_Start);
    pending = CMD_EMERGENCY;
    TIM1->CCR1 = TIM1->CCR2 = TIM1->CCR3 = 1234;
    tick(1);
    Moto_Set_State(moto_Start);
    assert(M0_Param.State == moto_Stop && g_stop_reason == 2);
    assert(!(TIM1->CCR1 | TIM1->CCR2 | TIM1->CCR3));
    pending = 0;

    M0_Param.Mode = Position_Mode;
    Moto_Set_State(moto_Start);
    M0_Param.pos_tgt = 3.0f;
    M0_Param.Id_tgt = M0_Param.Iq_tgt = 0.7f;
    s_trajectory.raw_rpm = s_prev_alpha_v = s_prev_beta_v = 2.0f;
    s_position_divider = 2;
    Moto_Set_State(moto_Stop);
    assert(M0_Param.pos_tgt == 1.0f && M0_Param.pos_ref == 1.0f);
    assert(!M0_Param.Id_tgt && !M0_Param.Iq_tgt);
    assert(!s_trajectory.raw_rpm && !s_position_divider && !s_prev_alpha_v && !s_prev_beta_v);
    M0_Param.pos_tgt = 2.0f;
    tick(10);
    assert(M0_Param.pos_tgt == 2.0f);

    /* Position loop uses production scheduler and planner with synthetic encoder. */
    M0_Param.pos_acc=900; M0_Param.pos_vmax=60; M0_Param.pos_kp=480;
    M0_Param.spd_iq_max=1.2f; M0_Param.vofa_grp=VOFA_GRP_SERVO;
    M0_Param.cog_en=0; M0_Param.enc_dir=1;
    #define S M0_Param.servo
    for (int smooth=0;smooth<=1;smooth++) {
        S.s_curve=smooth; S.ff=1;
        fake_pos=359/POS_DEG_PER_RAD;
        Moto_Set_State(moto_Start);
        S.request=10/POS_DEG_PER_RAD; S.pending=1;
        tick(20);
        assert(fabsf(S.goal-370)<.001f);
        float lastA=0, maxA=0;
        for (int i=0;i<5000;i++) {
            if (i==300) { assert(S.phase==5); S.pending=2; S.request=1080; }
            if (i==420) { assert(S.velocity>59 && M0_Param.spd_ref>58); S.pending=2; S.request=-360; }
            fake_pos=foc_wrap_2pi(S.ref/POS_DEG_PER_RAD);
            tick(20);
            assert(M0_Param.State==moto_Start && fabsf(S.accel)<901);
            if (smooth) assert(fabsf(S.accel-lastA)<57);
            lastA=S.accel; maxA=fmaxf(maxA,fabsf(lastA));
        }
        printf("PASS 359->370, retarget +60 RPM to negative, curve=%d maxAccel=%.2f end=%.4f\n",smooth,maxA,S.meas);
        assert(S.phase==5 && fabsf(S.meas+360)<.001f && S.goal==-360);
        S.pending=3; S.request=5;
        for(int i=0;i<400;i++){fake_pos=foc_wrap_2pi(S.ref/POS_DEG_PER_RAD);tick(20);}
        assert(S.phase==5 && S.goal==-355);
        S.pending=4; S.request=30;
        int changes=0;
        for(int i=0;i<6000;i++){
            float prev=S.goal;
            fake_pos=foc_wrap_2pi(S.ref/POS_DEG_PER_RAD);tick(20);
            changes+=S.goal!=prev;
        }
        assert(!S.auto_run && S.phase==5 && changes==6 && S.goal==-355);
        S.pending=POS_REQ_FF_PAIR;S.request=5;S.ff=.80f;S.test_ff=.88f;changes=0;
        for(int i=0;i<11000;i++){
            float prev=S.goal;
            fake_pos=foc_wrap_2pi(S.ref/POS_DEG_PER_RAD);tick(20);
            changes+=S.goal!=prev;
            assert(S.ff==.80f);
            if(changes==7)assert(s_position.ff_stage==2);
        }
        assert(!S.auto_run && !s_position.ff_stage && changes==12 && S.goal==-355);
        Moto_Set_State(moto_Stop);
        assert(!S.auto_run && !S.pending && !S.phase);
    }
    for(int reason=11;reason<=14;reason++) {
        fake_pos=1; S.phase=0;
        Moto_Set_State(moto_Start);
        S.request=reason==11?90:reason==14?6000:10; S.pending=3;
        if(reason==12) M0_Param.Iq_tgt=1.1f;
        tick(50000);
        assert(M0_Param.State==moto_Stop && g_stop_reason==reason && S.phase==reason);
    }
    S.phase=0; S.fit=3; g_enc.fit_ready=1; g_enc.fit_dir=1; g_enc.fit_error=.01f;
    Moto_Set_State(moto_Start);tick(1200);
    assert(fabsf(S.meas-0.99f*POS_DEG_PER_RAD)<.001f && S.phase==5);
    S.pending=4; S.request=45; tick(20);assert(S.auto_run);
    pending=CMD_STOP; tick(1);pending=0;
    assert(!S.auto_run && !S.pending && !S.phase && M0_Param.State==moto_Stop);
    puts("PASS servo protection, fit, settle, 3 returns and preemption");
    /* 异常时必须停止；无效参考不能驱动 PWM，也不能触发整数溢出。 */
    S.fit = 0;
    M0_Param.pos_acc = 0;
    Moto_Set_State(moto_Start);
    tick(POS_LOOP_DIV);
    assert(M0_Param.State == moto_Stop && S.phase == POS_FAULT_RANGE);
    M0_Param.pos_acc = 900.0f;
    Moto_Set_State(moto_Start);
    S.pending = POS_REQ_ABS_DEG;
    S.request = NAN;
    tick(POS_LOOP_DIV);
    assert(M0_Param.State == moto_Stop && S.phase == POS_FAULT_RANGE);

    M0_Param.Mode = Current_Mode;
    for (unsigned fault = 0; fault < 4; ++fault) {
        unsigned before = pwm_updates;
        Moto_Set_State(moto_Start);
        assert(M0_Param.State == moto_Start);
        if (fault == 0) M0_Param.DC = 0.0f;
        if (fault == 1) M0_Param.Iq_tgt = INFINITY;
        if (fault == 2) M0_Param.Id = NAN;
        if (fault == 3) M0_Param.cur_kp = NAN;
        Moto_Current_Loop();
        assert(M0_Param.State == moto_Stop && g_stop_reason == 8u && pwm_updates == before);
        M0_Param.DC = 24.0f;
        M0_Param.Id = 0.0f;
        M0_Param.cur_kp = 1.0f;
    }
    #undef S

    pending=0; healthy=ready=1;
    Moto_Set_State(moto_Stop);
    M0_Param.Mode=MIT_Mode;M0_Param.vofa_grp=12;M0_Param.cur_ang_src=CUR_ANG_ENC;
    M0_Param.spd_iq_max=.8f;M0_Param.calib_ok=1;M0_Param.Ts=.00005f;M0_Param.DC=24;
    M0_Param.cur_kp=1;M0_Param.cur_ki=0;M0_Param.enc_dir=1;
    g_enc.rpm=0;M0_Param.Id=M0_Param.Iq=0;
    MotoMitState *m=&M0_Param.mit;
    m->phase=MIT_WAIT;m->ticks_left=200;m->origin_rad=1;m->kt=.1f;
    Moto_Set_State(moto_Start);tick(1);
    assert(M0_Param.State==moto_Start && M0_Param.Iq_tgt==0);
    m->phase=MIT_ACTIVE;m->ticks_left=10000;m->kp=.2f;m->kd=.02f;
    m->target_rad=.1f;m->target_rad_s=1;m->ff_nm=.01f;
    tick(1);assert(fabsf(M0_Param.Iq_tgt-.5f)<.0001f && M0_Param.cog_comp==0);
    m->target_rad=-1;tick(9999);assert(M0_Param.Iq_tgt==-.8f);
    tick(1);assert(m->phase==MIT_EXPIRED && M0_Param.State==moto_Stop && !M0_Param.Iq_tgt);
    m->phase=MIT_ACTIVE;m->ticks_left=500;m->origin_rad=7.25f;
    Moto_Set_State(moto_Start);tick(1);assert(fabsf(m->position_rad-.0331853f)<.0001f);
    g_enc.rpm=160;tick(1);assert(m->phase==MIT_FAULT && g_stop_reason==16 && !M0_Param.Iq_tgt);
    g_enc.rpm=0;
    puts("PASS MIT torque, current clamp, wrap, deadline and speed protection");

    ADC1->JDR1 = 0;
    Moto_Calib_Restart();
    tick(1);
    assert(!Moto_CurrentOffsetReady() && g_stop_reason == 9);
    assert(M0_Param.ADC_offet_Ia == 2048);
    ADC1->JDR1 = 1024;
    Moto_Calib_Restart();
    tick(500);
    assert(!Moto_CurrentOffsetReady() && g_stop_reason == 9);
    assert(M0_Param.ADC_offet_Ia == 2048);
    puts("PASS control: JEOS, calibration, stop interlock, Flash guard, dq limit, encoder loss, position reset");
    return 0;
}
