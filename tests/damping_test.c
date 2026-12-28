/* Simulate a stationary motor. No device I/O and no direct modification of PI states. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define __IO volatile
static struct { uint32_t JDR1; } adc;
#define ADC1 (&adc)
#define ADC2 (&adc)
#include "moto_current.c"
/* 此单测只覆盖有感阻尼，无感交接由 control_test 调用真实实现。 */
void Moto_SL_Reference(float *d, float *q) { (void)d; (void)q; }

struct Moto_Param M0_Param;
volatile uint8_t g_stop_reason, VOFA_CalibResult;
float Moto_SL_OpenTarget(void) { return M0_Param.if_target_rpm; }
float _my_sinf(float x) { return sinf(x); }
float _my_cosf(float x) { return cosf(x); }
Enc_Data_t g_enc;
SMO_t SMO;
float g_sl_align_off;
uint8_t Vofa_ProtoStopPending(void) { return 0u; }
uint8_t Moto_SamplingReady(void) { return 1u; }
uint8_t Enc_IsHealthy(void) { return 1u; }
void Enc_Update(void) {}
float Enc_Theta(float a, float b, float c) { return 0.0f; }
void SMO_Update(float a, float b, float c, float d, float t) {}
float Cog_Comp(void) { return 0.02f; }
void Moto_DSP(struct Moto_Param *m) {}
void Moto_upDate(struct Moto_Param *m) {}
void Moto_OpenLoop_Stage(float a, float b) {}
void Moto_OpenLoop_Angle(float t) {}
void Moto_Set_State(enum Moto_State state) { M0_Param.State = state; }

static void setup(uint8_t enabled)
{
    memset(&M0_Param, 0, sizeof M0_Param);
    Moto_Current_Reset();
    assert(Moto_Current_SetDamping(enabled));
    M0_Param.DC = 24.0f;
    M0_Param.Ts = 1.0f / Cur_Loop_Fre;
    M0_Param.Mode = Current_Mode;
    M0_Param.calib_ok = 1u;
    M0_Param.cur_ang_src = CUR_ANG_ENC;
    M0_Param.State = moto_Start;
    M0_Param.cur_kp = 1.0f;  /* Observe reference via Ud/Uq until real tuning is applied. */
    M0_Param.Rs = M_4310_Rs;
    M0_Param.Ls = M_4310_Ls;
}

static void test_modes(void)
{
    assert(Moto_Current_GetDamping() == 0u);
    assert(!Moto_Current_SetDamping(2u));
    setup(0u);
    assert(!Moto_Current_SetDamping(1u));
    assert(Moto_Current_GetDamping() == 0u);
    M0_Param.Id_tgt = 0.5f;
    Moto_Current_Loop();
    assert(fabsf(M0_Param.Ud - 0.25f) < 1e-6f);
    setup(1u);
    M0_Param.cog_en = 1u;
    /* Exercise the actual switch ramp before checking the feedforward path. */
    for (unsigned n = 0; n < 200; ++n) {
        Moto_Current_Loop();
        assert(fabsf(M0_Param.Uq - M0_Param.cog_comp) < 1e-6f);
    }
    assert(fabsf(M0_Param.cog_comp - 0.020f) < 1e-6f);
    M0_Param.Id_tgt = 0.5f;
    M0_Param.Iq_tgt = -0.5f;
    Moto_Current_Loop();
    assert(fabsf(M0_Param.Ud - 0.075f) < 1e-6f);
    assert(fabsf(M0_Param.Uq + 0.075f - M0_Param.cog_comp) < 1e-6f);
    Moto_Current_Reset();
    assert(Moto_Current_GetDamping() == 1u);
    M0_Param.Id_tgt = M0_Param.Iq_tgt = 0.0f;
    M0_Param.cog_en = 0u;
    Moto_Current_Loop();
    assert(M0_Param.Ud == 0.0f && M0_Param.Uq == 0.0f);
    M0_Param.Id_tgt = M0_Param.Iq_tgt = CUR_TGT_MAX_A;
    for (unsigned n = 0; n < 60; ++n) {
        Moto_Current_Loop();
        assert(M0_Param.cur_umag <= CUR_TGT_MAX_A + 1e-5f);
    }
    assert(fabsf(M0_Param.cur_umag - CUR_TGT_MAX_A) < 1e-5f);
    setup(1u);
    M0_Param.Mode = Speed_Mode;
    M0_Param.Iq_tgt = 0.50f;
    Moto_Current_Loop();
    assert(fabsf(M0_Param.Uq - 0.50f) < 1e-6f);
    setup(1u);
    M0_Param.cur_ang_src = CUR_ANG_OL;
    M0_Param.ol_align_i_a = M0_Param.Id_tgt = 0.50f;
    Moto_Current_Loop();
    assert(fabsf(M0_Param.Ud - 0.25f) < 1e-6f);
}

/* Zero-order hold with 1, 1.5 or 2 ticks of assumed extra actuation delay.
 * Exact RL integration in two half-steps. The delays are scenarios, not measurements. */
static float simulate(unsigned hz, unsigned half_ticks, uint8_t enabled)
{
    const float a = expf(-0.5f * M_4310_Rs / (M_4310_Ls * Cur_Loop_Fre));
    const float b = (1.0f - a) / M_4310_Rs;
    float u[3] = {0}, peak = 0, trough = 0;
    float kp, ki;
    unsigned t10 = 0, t90 = 0;
    setup(enabled);
    foc_current_pi_tune((float)hz, M0_Param.Ls, M0_Param.Rs, M0_Param.Ts, &kp, &ki);
    M0_Param.cur_kp = kp;
    M0_Param.cur_ki = ki;
    for (unsigned n = 0; n < 400; ++n) {
        M0_Param.Id_tgt = (n < 200) ? 0.5f : 0.0f;
        Moto_Current_Loop();
        assert(M0_Param.cur_umag < M0_Param.DC * _SQRT3_div_3);
        u[2] = u[1];
        u[1] = u[0];
        u[0] = M0_Param.Ud;
        M0_Param.Id = a * M0_Param.Id + b * u[(half_ticks + 1) / 2];
        M0_Param.Id = a * M0_Param.Id + b * u[half_ticks / 2];
        if (n < 200) {
            if (M0_Param.Id > peak) { peak = M0_Param.Id; }
            if (!t10 && M0_Param.Id >= 0.05f) { t10 = n + 1; }
            if (!t90 && M0_Param.Id >= 0.45f) { t90 = n + 1; }
        } else if (M0_Param.Id < trough) { trough = M0_Param.Id; }
        if (n == 199 || n == 399) { assert(fabsf(M0_Param.Id - M0_Param.Id_tgt) < 1e-5f); }
    }
    assert(t10 && t90 > t10 && t90 <= 20);
    float overshoot = fmaxf(0, peak - 0.5f) * 200;
    assert(fabsf(overshoot + trough * 200) < 0.01f);
    printf("%4u Hz  %.1f ticks  smooth=%d  overshoot=%.2f%%  rise=%u us\n",
           hz, half_ticks * 0.5, enabled, overshoot, (t90 - t10) * 50);
    return overshoot;
}

int main(void)
{
    test_modes();
    for (unsigned hz = 800; hz <= 1000; hz += 200) {
        for (unsigned delay = 2; delay <= 4; ++delay) {
            float raw = simulate(hz, delay, 0u);
            float smooth = simulate(hz, delay, 1u);
            assert(smooth < 10.0f && smooth <= raw + 0.01f);
            if (raw > 1.0f) { assert(smooth < raw * 0.5f); }
        }
    }
    puts("PASS reference smoothing: stop guard, reset, bypass, vector limit, RL step response");
    return 0;
}
