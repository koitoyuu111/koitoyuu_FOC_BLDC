/* Run via control_test.py. Only the peripheral interfaces and other loops are mocked. */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
/* MinGW 的默认断言会弹窗，使无人值守测试只能等到超时。 */
#undef assert
#define assert(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define __IO volatile
#define __get_IPSR() 0u
#define __get_PRIMASK() 0u
static struct { uint32_t CCR1, CCR2, CCR3, SR; } timer;
static struct { uint32_t ISR, JDR1, JDR2; } master, slave;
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
/* 位置保护试验注入固定转矩，不让速度环覆盖它。无感路径使用生产速度 PI。 */
static void fake_position_pi(float target) { Moto_Current_Loop(); }
#define Moto_Speed_PI fake_position_pi
#include "moto_pos.c"
#undef Moto_Speed_PI
#include "control_functions.inc"
#include "moto_openloop.c"
#include "moto_sl.c"
#include "SMO.c"

static uint8_t pending, ready, healthy, clock_events;
static unsigned samples;
volatile uint8_t g_stop_reason;
Enc_Data_t g_enc;
volatile uint8_t VOFA_CalibResult;
uint8_t Vofa_ProtoStopPending(void) { return pending; }
uint8_t Moto_SamplingReady(void) { return ready; }
uint8_t Enc_IsHealthy(void) { return healthy; }
void Enc_MechFiltered_Reset(void) {}
void Enc_Update(void) { samples++; }
void Calib_ThetaAccum(void) {}
void Calib_EncDirCheck(void) {}
uint8_t Calib_AutoBusy(void) { return 0; }
float Cog_Comp(void) { return 0.5f; }
void Moto_DSP(struct Moto_Param *m) {}
static unsigned pwm_updates;
void Moto_upDate(struct Moto_Param *m) { ++pwm_updates; }
void Moto_VOFA_Update(void) {}

#include "moto_speed.c"
float Enc_MechRadDir(float d) { return 1.0f; }
static float fake_pos=1;
float Enc_MechFiltered(float t, float d,float offset) { return fake_pos-offset; }

#include "Moto_Identify.c"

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

/* 在每个 ADC 周期前注入可重复的观测结果，仍走实际调度、换相和电流环。 */
static void sl_tick(float rpm, float emf)
{
    SMO.n_rpm = rpm;
    SMO.omega_e = rpm * (_2PI * M_4310_Pole / 60.0f);
    SMO.dir = rpm < 0.0f ? -1.0f : 1.0f;
    SMO.theta_e = foc_wrap_2pi(M0_Param.wt + 0.2f);
    SMO.E_mag = emf;
    SMO.lock_quality = 0.0f;
    SMO.reacq_cnt = 0;
    tick(1);
}

static void sl_start(enum Moto_Mode mode, float rpm)
{
    Moto_Set_Mode(mode);
    SMO_Init();
    M0_Param.smo_en = M0_Param.sl_auto_en = 1u;
    M0_Param.smo_zero_off = 0.0f;
    M0_Param.Pole = M_4310_Pole;
    M0_Param.ol_stage = OL_RUN;
    M0_Param.ol_theta = M0_Param.wt = 6.2f;
    M0_Param.ol_w = rpm * (_2PI * M_4310_Pole / 60.0f);
    M0_Param.if_target_rpm = rpm;
    M0_Param.if_iq = 0.45f;
    M0_Param.if_acc_rpm_s = 20.0f;
    Moto_Set_State(moto_Start);
}

/* 以正交反电势触发真实 SMO_Update，不能只向计数器写入阈值。 */
static void test_smo_protection(void)
{
    SMO_Init();
    smo_reacq_window(1);
    for(unsigned i=1;i<SMO_REACQ_WINDOW_N;i++)smo_reacq_window(0);
    assert(SMO.reacq_cnt==1);
    smo_reacq_window(1);
    assert(SMO.reacq_cnt==1);
    sl_start(SL_Speed_Mode,200);
    for(unsigned i=0;i<SL_AUTO_UP_N+SL_BLEND_N;i++)sl_tick(200,3);
    assert(Moto_SL_Stage()==65);
    SMO_Reset();
    unsigned n=0;
    while(++n<SMO_REACQ_WINDOW_N && SMO.reacq_cnt<3){
        float ex=5*cosf(SMO.theta_pll),ey=5*sinf(SMO.theta_pll);
        SMO.E_alpha=ex;SMO.E_beta=ey;
        SMO.i_alpha_hat=ex*s_smo_phi_eff/SMO_KS_FIXED;
        SMO.i_beta_hat=ey*s_smo_phi_eff/SMO_KS_FIXED;
        SMO_Update(0,0,0,0,1.f/20000);
    }
    assert(SMO.reacq_cnt==3);
    Moto_SL_Speed_Loop();
    assert(Moto_SL_Stage()==71 && M0_Param.State==moto_Stop && VOFA_CalibResult==36);
    printf("PASS PLL three real reacquisitions by tick %u, rolling expiry, stop 71\n",n-1);
}

static void test_sl_exit(void)
{
    g_enc.en=healthy=1;g_enc.missed=0;
    for(int dir=-1;dir<=1;dir+=2){
        sl_start(SL_Speed_Mode,dir*200);
        for(unsigned k=0;k<SL_AUTO_UP_N+SL_BLEND_N;k++)sl_tick(dir*200,3);
        assert(Moto_SL_Stage()==65);
        M0_Param.if_target_rpm=M0_Param.spd_target_rpm=dir*100;
        for(unsigned k=1;k<SL_AUTO_DN_N;k++)sl_tick(dir*100,1.5f);
        float prev=M0_Param.iq_applied_ref;
        for(unsigned k=0;k<SL_RETURN_N;k++){
            sl_tick(dir*100,1.5f);
            assert(fabsf(M0_Param.iq_applied_ref-prev)<.002f);
            prev=M0_Param.iq_applied_ref;
            if(k+1<SL_RETURN_N)assert(Moto_SL_Stage()==67 && !Moto_SL_Engage());
        }
        assert(fabsf(prev-dir*.45f)<.001f && M0_Param.ol_w*dir>0);
        M0_Param.if_target_rpm=-dir*200;
        sl_tick(dir*100,1.5f);
        assert(Moto_SL_Stage()==68 && M0_Param.iq_applied_ref*dir>0);
        M0_Param.ol_w=0;
        g_enc.rpm=30;
        for(unsigned k=0;k<SL_RELEASE_N;k++)sl_tick(0,0);
        assert(Moto_SL_Stage()==70 && !M0_Param.iq_applied_ref);
        for(unsigned k=0;k<SL_REST_N;k++)sl_tick(0,0);
        assert(Moto_SL_Stage()==70);
        g_enc.rpm=0;
        for(unsigned k=0;k<SL_REST_N;k++)sl_tick(0,0);
        assert(Moto_SL_Stage()==61 && M0_Param.if_target_rpm==-dir*200);
        Moto_Set_State(moto_Stop);
    }
    sl_start(IF_Mode,200);M0_Param.sl_auto_en=0;
    for(unsigned k=0;k<20;k++)sl_tick(200,3);
    M0_Param.if_target_rpm=-200;
    for(unsigned k=0;k<10;k++){sl_tick(200,3);assert(M0_Param.iq_applied_ref>0);}
    M0_Param.ol_w=0;g_enc.missed=1;
    for(unsigned k=0;k<SL_RELEASE_N+SL_REST_TIMEOUT_N;k++)sl_tick(0,0);
    assert(Moto_SL_Stage()==76 && M0_Param.State==moto_Stop);
    g_enc.missed=0;
    sl_start(SL_Speed_Mode,200);
    for(unsigned k=0;k<SL_AUTO_UP_N+SL_BLEND_N;k++)sl_tick(200,3);
    M0_Param.sl_auto_en=0;
    M0_Param.if_target_rpm=M0_Param.spd_target_rpm=-200;
    for(unsigned k=0;k<11000;k++)sl_tick(fmaxf(100,200-.01f*k),1.5f);
    assert(Moto_SL_Stage()==67 || Moto_SL_Stage()==68);
    assert(M0_Param.ol_w>0 && M0_Param.Iq_tgt>0);
    Moto_Set_State(moto_Stop);
    sl_start(SL_Speed_Mode,200);
    for(unsigned k=0;k<SL_AUTO_UP_N+SL_BLEND_N;k++)sl_tick(200,3);
    M0_Param.if_target_rpm=M0_Param.spd_target_rpm=0;
    for(unsigned k=0;k<SL_REST_TIMEOUT_N+10000 && M0_Param.State==moto_Start;k++)sl_tick(200,3);
    assert(Moto_SL_Stage()==75 && M0_Param.State==moto_Stop);
    puts("PASS +/- smooth handback, reversal, unload, standstill and stale encoder timeout");
}

static void test_bias_idn(void)
{
    Moto_Set_Mode(Speed_Mode);M0_Param.calib_ok=1;healthy=1;M0_Param.smo_en=1;
    g_enc.rpm=0;g_enc.raw=0;g_enc.missed=0;M0_Param.theta_off=0;M0_Param.enc_dir=1;
    M0_Param.Id=M0_Param.Iq=0;M0_Param.cog_en=0;
    Moto_Set_State(moto_Start);
    M0_Param.smo_zero_off=.08f;M0_Param.smo_cal_on=1;
    SMO_Init();SMO.theta_e=1.25f;
    Cur_CollectBias();
    assert(!M0_Param.smo_cal_on && VOFA_CalibResult==44 && M0_Param.smo_zero_off==.08f);
    for(int dir=-1;dir<=1;dir+=2){
        M0_Param.smo_cal_on=1;M0_Param.smo_cal_cnt=0;
        SMO.E_mag=3;SMO.n_rpm=g_enc.rpm=dir*200;
        for(unsigned k=0;k<SMO_BIAS_TICKS;k++){
            SMO.theta_e=(k&1?179.f:181.f)*_PI/180;
            Cur_CollectBias();
        }
        assert(VOFA_CalibResult==45 && fabsf(fabsf(M0_Param.smo_zero_off)-_PI)<.001f);
    }
    M0_Param.smo_cal_on=1;M0_Param.smo_cal_cnt=0;
    Cur_CollectBias();g_enc.missed=1;Cur_CollectBias();g_enc.missed=0;
    assert(VOFA_CalibResult==44 && fabsf(fabsf(M0_Param.smo_zero_off)-_PI)<.001f);
    Moto_Set_State(moto_Stop);g_enc.rpm=0;
    ADC1->JDR2=1420;M0_Param.Ialpha=M0_Param.Ibeta=0;
    M0_Param.Rs=5.23f;M0_Param.Ls=.002f;M0_Param.cur_ki=1.314f;SMO_Init();
    Moto_Identify_Start();
    st=IDN_RES;flag=5;cavg[0]=.20f;cavg[1]=.35f;vset[0]=1;vset[1]=1.9f;
    Moto_Identify_Step();
    assert(st==IDN_IND && fabsf(rs-6)<.001f);
    Moto_Identify_Abort();
    assert(M0_Param.Rs==5.23f && M0_Param.cur_ki==1.314f && SMO.Rs==5.23f);
    for(int trial=0;trial<4;trial++){
        Moto_Identify_Start();st=IDN_ENC;vset[1]=1.9f;rs=6;ls=.003f;
        for(int pose=0;pose<4 && M0_Param.State==moto_Start;pose++){
            g_enc.raw=(pose&1)?100:(trial==0?101:37549);
            if(trial==1 && pose==3)g_enc.raw=8000;
            if(trial==2 && pose==3)g_enc.missed=1;
            if(pose&1)ud=1.9f;else uq=1.9f;
            for(int k=0;k<2000 && M0_Param.State==moto_Start;k++)Moto_Identify_Step();
        }
        g_enc.missed=0;
        if(trial<3)assert(VOFA_CalibResult==13 && M0_Param.Rs==5.23f && M0_Param.theta_off==0 && M0_Param.calib_ok);
        else assert(M0_Param.State==moto_Stop && VOFA_CalibResult==11 && M0_Param.Rs==6 && SMO.Rs==6 && SMO.Ls==ls && M0_Param.enc_dir==1);
    }
    Moto_Set_State(moto_Stop);
    puts("PASS circular bias, stale frame, IDN abort, one-count motion, second round and synchronized commit");
}

/* 用录波中的约 82° 初始夹角，检查整个过渡及保护。外设反馈由试验注入。 */
static void test_handoff(void)
{
    float ch[12];
    for (int sign=-1; sign<=1; sign+=2) {
        sl_start(IF_Mode,sign*200);
        M0_Param.spd_iq_max=.5f;
        M0_Param.spd_kp=SPD_KP_DEF;
        M0_Param.spd_ki=SPD_KI_DEF;
        M0_Param.Id=g_sl_id_ref_a=0;
        M0_Param.Iq=M0_Param.iq_applied_ref=sign*.45f;
        SMO.theta_e=foc_wrap_2pi(M0_Param.wt+sign*82*_PI/180);
        SMO.n_rpm=sign*200;SMO.E_mag=3;
        SMO.omega_e=M0_Param.w=M0_Param.ol_w;
        assert(Moto_SL_Engage());
        float d=0,q=M0_Param.Iq_tgt;
        Moto_SL_Reference(&d,&q);
        assert(fabsf(d)<1e-5f && fabsf(q-sign*.45f)<1e-5f);
        assert(fabsf(M0_Param.spd_integ-sign*.03f)<1e-6f);
        read_handoff(ch);
        assert(ch[0]==sign*200 && ch[11]==64 && fabsf(ch[10]-sign*.06263f)<.0001f);
        g_enc.missed=1;read_handoff(ch);assert(ch[11]==-64);g_enc.missed=0;
        float last=g_sl_align_off,prev_q=q,prev_d=d;
        for(unsigned i=0;i<SL_BLEND_N;i++) {
            sl_tick(sign*200,3);
            assert(fabsf(g_sl_align_off)<=fabsf(last) && fabsf(last-g_sl_align_off)<.002f);
            assert(hypotf(prev_q-M0_Param.iq_applied_ref,prev_d-g_sl_id_ref_a)<.002f);
            last=g_sl_align_off;prev_d=g_sl_id_ref_a;prev_q=M0_Param.iq_applied_ref;
        }
        assert(!last && !prev_d && fabsf(prev_q-sign*.03f)<1e-5f);
        read_handoff(ch);assert(ch[11]==65 && ch[3]==sign*200);
        for(unsigned i=1;i<SL_AUTO_DN_N;i++)sl_tick(sign*100,1.5f);
        assert(Moto_SL_Stage()==65);
        sl_tick(sign*100,1.5f);
        assert(Moto_SL_Stage()==74 && VOFA_CalibResult==40 && M0_Param.State==moto_Stop);
    }
    sl_start(IF_Mode,200);
    for(unsigned i=0;i<SL_AUTO_UP_N;i++)sl_tick(200,3);
    for(unsigned i=0;i<SL_TIMEOUT_N;i++)sl_tick(200,.7f);
    assert(Moto_SL_Stage()==75 && VOFA_CalibResult==41);
    puts("PASS group 13, +/-82 deg handoff, projected current, PI takeover, timeout and underspeed");
}

static void test_sensorless(void)
{
    for (unsigned path = 0; path < 2; ++path) {
        const float rpm = path ? -200.0f : 200.0f;
        sl_start(path ? IF_Mode : SL_Speed_Mode, rpm);
        unsigned before = pwm_updates;
        for (unsigned i=0; i<SL_AUTO_UP_N-1; ++i) sl_tick(rpm,3);
        assert(M0_Param.cur_ang_src == CUR_ANG_OL);
        float previous = M0_Param.wt;
        sl_tick(rpm,3);
        assert(M0_Param.cur_ang_src == CUR_ANG_SMO && M0_Param.Mode == SL_Speed_Mode);
        assert(fabsf(foc_wrap_pi(M0_Param.wt - previous)) < .00001f);
        assert(pwm_updates - before == SL_AUTO_UP_N);
        assert(M0_Param.spd_target_rpm == rpm);
        for (unsigned i=0; i<SL_LOST_N; ++i) sl_tick(0,0);
        assert(M0_Param.State==moto_Stop && g_stop_reason==8 && !M0_Param.Iq_tgt);
    }
    /* 前一轮接近满窗时停止，重新启动须拿到全新的窗口。 */
    sl_start(IF_Mode, 200);
    for (unsigned i=1; i<SL_AUTO_UP_N; ++i) sl_tick(200,3);
    Moto_Set_State(moto_Stop);
    assert(g_sl_auto_dbg == -1 && !M0_Param.if_target_rpm && !SMO.n_rpm);
    sl_start(SL_Speed_Mode, 200);
    sl_tick(200,3);
    assert(M0_Param.cur_ang_src == CUR_ANG_OL && s_window_ticks==1);
    for (unsigned i=0; i<SL_AUTO_UP_N; ++i) sl_tick(-200,3);
    assert(M0_Param.cur_ang_src == CUR_ANG_OL);

    /* 手动请求不能绕过对齐、待处理停止或非有限观测值。重复请求不重启交接。 */
    sl_start(IF_Mode, 200);
    M0_Param.sl_auto_en=0;
    SMO.n_rpm=200;SMO.E_mag=3;SMO.theta_e=0.1f;
    M0_Param.ol_stage=OL_ALIGN;assert(!Moto_SL_Engage());
    M0_Param.ol_stage=OL_RUN;pending=CMD_STOP;assert(!Moto_SL_Engage());pending=0;
    SMO.n_rpm=NAN;assert(!Moto_SL_Engage());
    SMO.n_rpm=-200;assert(!Moto_SL_Engage());
    SMO.n_rpm=200;SMO.reacq_cnt=SL_LOST_REACQ;assert(!Moto_SL_Engage());
    SMO.reacq_cnt=0;SMO.lock_quality=1;assert(!Moto_SL_Engage());SMO.lock_quality=0;
    M0_Param.w=SMO.omega_e;M0_Param.cur_i_q=.25f;M0_Param.Iq=.1f;M0_Param.spd_iq_max=.012f;
    assert(Moto_SL_Engage() && M0_Param.cur_i_q==.25f && M0_Param.Iq_tgt==.012f);
    assert(!Moto_SL_Engage() && M0_Param.State==moto_Start);
    M0_Param.if_target_rpm=M0_Param.spd_target_rpm=0;
    M0_Param.sl_auto_en=1;
    for (unsigned i=1; i<SL_AUTO_DN_N; ++i) sl_tick(100,1.5f);
    assert(M0_Param.cur_ang_src==CUR_ANG_SMO && g_sl_spd_ref>170 && g_sl_spd_ref<190);
    sl_tick(100,1.5f);
    assert(M0_Param.cur_ang_src==CUR_ANG_OL && M0_Param.State==moto_Start);
    assert(!M0_Param.if_target_rpm && Moto_SL_Stage()==69 && VOFA_CalibResult==39);
    assert(M0_Param.ol_stage==OL_RUN && M0_Param.ol_w>0);
    Moto_Set_State(moto_Stop);

    /* 低反电势达到停转时限后，微小残差不能在同一拍重新写入非零转速。 */
    SMO_Init();
    SMO.E_alpha=0.01f;
    s_stop_cnt=SMO_STOP_N-1;
    SMO_Update(0,0,0,0,1.0f/Cur_Loop_Fre);
    assert(!SMO.n_rpm && !SMO.pll_integ && !SMO.pll_err);
    SMO.lock_quality=.5f;s_reacq_left[0]=5;SMO_Reset();
    assert(!SMO.lock_quality && !s_reacq_left[0]);
    float ch[12];
    sl_start(SL_Speed_Mode, 200);
    M0_Param.theta_off=-.01f;
    g_enc.raw=0u;g_enc.missed=0u;
    float encoder_electrical = _2PI-.01f;
    M0_Param.calib_ok=healthy=1;
    SMO.theta_e=.21f;M0_Param.smo_zero_off=.2f;
    M0_Param.wt=2.5f;g_sl_align_off=.4f;
    read_smo(ch);
    assert(ch[6]==51 && ch[1]==encoder_electrical && fabsf(ch[2]-.02f)<1e-5f);
    M0_Param.cur_ang_src=CUR_ANG_SMO;M0_Param.wt=.01f;
    g_enc.raw=4096u;
    encoder_electrical=_2PI*14.0f/512.0f-.01f;
    SMO.n_rpm=200;g_enc.rpm=180;
    read_smo(ch);
    assert(ch[6]==52 && fabsf(ch[1]-encoder_electrical)<1e-5f && fabsf(ch[2]+encoder_electrical-.01f)<1e-5f);
    assert(ch[3]==200 && ch[4]==180 && ch[9]==.4f);
    M0_Param.enc_dir=-1;
    read_smo(ch);
    assert(fabsf(ch[1]-(_2PI-_2PI*14.0f/512.0f-.01f))<.00002f && ch[4]==-180);
    M0_Param.enc_dir=1;
    g_enc.missed=1;read_smo(ch);assert(ch[1]==-1 && ch[2]==-4);
    g_enc.missed=0;
    healthy=0;read_smo(ch);assert(ch[1]==-1 && ch[2]==-4);
    healthy=1;M0_Param.calib_ok=0;read_smo(ch);assert(ch[1]==-1 && ch[2]==-4);
    M0_Param.calib_ok=1;M0_Param.smo_en=0;read_smo(ch);
    assert(ch[6]==54 && fabsf(ch[1]-encoder_electrical)<1e-5f && ch[2]==-4);
    Moto_Set_State(moto_Stop);
    read_smo(ch);assert(ch[6]==50 && ch[2]==-4);
    puts("PASS group 5 independent encoder electrical angle, wrap, phase and invalid data");
    puts("PASS I/F to SMO: both entries, directions, window, PWM continuity, guards, loss, zero and reset");
}
int main(void)
{
    for(int i=-4096;i<=4096;++i){
        const float r=(float)i*(_2PI/4096.f);
        assert(fabsf(_my_sinf(r)-sinf(r))<.000006f);
        assert(fabsf(_my_cosf(r)-cosf(r))<.000006f);
    }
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

    test_handoff();
    test_sensorless();
    test_smo_protection();
    test_sl_exit();
    test_bias_idn();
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
