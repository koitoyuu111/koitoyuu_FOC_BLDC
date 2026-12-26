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
void Moto_upDate(struct Moto_Param *m) {}
void Moto_VOFA_Update(void) {}
void Moto_OpenLoop_Stage(float a, float b) {}
void Moto_OpenLoop_Angle(float t) {}
void Moto_Open_Loop(void) {}
void Moto_Speed_Loop(void) {}
float Enc_MechRadDir(float d) { return 1.0f; }
float Enc_MechFiltered(float t, float d) { return 1.0f; }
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
    s_pos_v = s_u_al_prev = s_u_be_prev = 2.0f;
    s_pos_div = 2;
    Moto_Set_State(moto_Stop);
    assert(M0_Param.pos_tgt == 1.0f && M0_Param.pos_ref == 1.0f);
    assert(!M0_Param.Id_tgt && !M0_Param.Iq_tgt);
    assert(!s_pos_v && !s_pos_div && !s_u_al_prev && !s_u_be_prev);
    M0_Param.pos_tgt = 2.0f;
    tick(10);
    assert(M0_Param.pos_tgt == 2.0f);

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
