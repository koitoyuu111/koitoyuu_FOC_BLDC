/* From project root, compile with gcc -std=c11 -O2 -Wall -Wextra -Werror
 * -Wno-pointer-to-int-cast -I tests/feedback -I koitoyuu_FOC_4310/Core/Inc
 * -I koitoyuu_FOC_4310/MDK-ARM/Hardware tests/feedback/feedback.c -lm
 * The mock never dereferences DMA address registers on the 64-bit host. */
#include <assert.h>
#include <stdio.h>
#include "encoder.c"
#include "calib_cog.c"

struct Moto_Param M0_Param;
volatile uint8_t g_stop_reason, VOFA_CogState, VOFA_CogBad;
volatile float VOFA_CogRaw, VOFA_CogAmp;
uint8_t Cog_IsValid(void) { return 1; }
uint8_t Calib_AutoBusy(void) { return 0; }
uint32_t Cog_CheckSum(const Cog_Data *d) { (void)d; return 0; }
void Moto_Current_Reset(void) {}
void Moto_Set_State(enum Moto_State state)
{
    M0_Param.State = state;
    if (state == moto_Stop) { tim.CCR1 = tim.CCR2 = tim.CCR3 = 0; }
}
void Moto_Set_Mode(enum Moto_Mode mode) { M0_Param.Mode = mode; M0_Param.State = moto_Stop; }

static void sample(uint32_t raw, unsigned status)
{
    assert(s_dma_armed);
    s_spi_rx_buf[2] = (uint8_t)(raw >> 13);
    s_spi_rx_buf[3] = (uint8_t)(raw >> 5);
    s_spi_rx_buf[4] = (uint8_t)(raw << 3);
    dma.ISR = status;
    Enc_Update();
}

static void acquire(uint32_t raw)
{
    for (unsigned i = 0; i < ENC_VALID_TICKS; ++i) {
        assert(!Enc_IsHealthy());
        sample(raw, DMA_ISR_TCIF3);
    }
    assert(Enc_IsHealthy() && g_enc.raw == raw && g_enc.missed == 0);
    assert(g_enc.rpm == 0.0f);
}

static void test_tracking(void)
{
    Enc_SetLpfFc(SPD_LPF_FC_DEF);
    Enc_SetEnabled(1);
    Enc_Update();
    sample(70000u, DMA_ISR_TCIF3);
    sample(0, 0);
    acquire(ENC_RES - 7u);
    for (int direction = -1; direction <= 1; direction += 2) {
        for (int base = 0; base <= 2; ++base) {
            /* Force histories near 256 turns and the 512-turn recenter. */
            s_th_acc = direction * (base * (1 << 29));
            for (unsigned j = 0; j < ENC_LSQ_N; ++j) { s_th_hist[j] = s_th_acc; }
            for (unsigned j = 0; j < 200; ++j) {
                sample(g_enc.raw + direction * 7, DMA_ISR_TCIF3);
            }
            assert(fabsf(g_enc.rpm_raw - direction * 7 * ENC_RPM_PER_CNT) < 1e-5f);
        }
    }
    uint32_t last = g_enc.raw;
    for (unsigned j = 0; j < ENC_PREDICT_TICKS; ++j) { sample(0, 0); }
    assert(Enc_IsHealthy() && g_enc.raw == (last + 7 * ENC_PREDICT_TICKS) % ENC_RES);
    sample(g_enc.raw + 7, DMA_ISR_TCIF3);
    assert(Enc_IsHealthy() && g_enc.missed == 0);
    last = g_enc.raw;
    sample(0, DMA_ISR_TCIF3 | DMA_ISR_TEIF4);
    sample(0, DMA_ISR_TCIF3 | DMA_ISR_TEIF3);
    sample(500000u, DMA_ISR_TCIF3);
    for (unsigned i = 0; i < 1000; ++i) { sample(0, 0); }
    assert(!Enc_IsHealthy() && g_enc.losses == 1 && g_enc.missed == 255);
    assert(g_enc.raw == (last + 7 * ENC_PREDICT_TICKS) % ENC_RES);
    assert(g_enc.rpm == 0 && g_enc.rpm_raw == 0 && g_enc.delta == 0);
    assert(Cog_Comp() == 0.0f);
    acquire(12345u);
    Enc_SetEnabled(0);
    assert(!Enc_IsHealthy() && !s_dma_armed);
    Enc_SetEnabled(1);
    Enc_Update();
    acquire(0);
    puts("PASS encoder acquisition, signed LSQ, wrap, recenter, DMA loss, recovery, enable");
}

static void test_coverage(void)
{
    for (unsigned point = 0; point < 2; ++point) {
        Cog_StartAuto((uint8_t)!point);
        Cog_AutoPoll();
        g_cog_tmr = COG_TICK_HZ;
        Cog_AutoPoll();
        assert(g_cog_st == (point ? COG_ST_POINT : COG_ST_SPIN_F));
        for (unsigned pass = 0; pass < 2; ++pass) {
            if (!point) {
                Cog_AutoPoll();
                g_cog_settled = 1;
            }
            assert(Cog_BinsCovered() == 0);
            for (unsigned i = 0; i < COG_N; ++i) {
                unsigned bin = pass ? COG_N - 1 - i : i;
                g_enc.raw = bin * COG_BIN + COG_BIN_HALF;
                for (unsigned repeat = 0; repeat < 3; ++repeat) {
                    g_cog_sub = 1;
                    g_cog_decim = 1;
                    g_cog_sub_tmr = 0;
                    Cog_AutoPoll();
                    assert(g_cnt[bin] == repeat + 1);
                    assert(Cog_BinsCovered() == i + 1);
                }
            }
            if (!pass) {
                g_cog_st = COG_ST_STOP1;
                g_cog_tmr = COG_TICK_HZ;
                Cog_AutoPoll();
            }
        }
        Cog_Abort();
        Moto_Set_Mode(Position_Mode);
        Cog_AutoPoll();
        assert(M0_Param.Mode == Position_Mode && !Cog_AutoBusy());
    }
    Cog_StartAuto(1);
    Cog_AutoPoll();
    for (unsigned i = 0; i <= ENC_PREDICT_TICKS; ++i) { sample(0, 0); }
    acquire(500u);
    Cog_AutoPoll();
    assert(Cog_State() == COG_ST_ABORT && M0_Param.State == moto_Stop);
    assert(!Cog_TakeSaveFlag());
    Cog_StartAuto(1);
    Cog_AutoPoll();
    g_cog_st = COG_ST_CALC; /* empty bins -> FAIL on the same call */
    Cog_AutoPoll();
    assert(Cog_State() == COG_ST_FAIL && M0_Param.State == moto_Stop);
    Moto_Set_Mode(Current_Mode);
    Cog_AutoPoll();
    assert(M0_Param.Mode == Current_Mode && !Cog_TakeSaveFlag());
    puts("PASS coverage for 1024 bins, both directions/modes, reset, abort after transient loss");
}

int main(void)
{
    test_tracking();
    M0_Param.cog_permille=1000; M0_Param.cog_delay_us=420;
    g_cog.lsb_a = 0.001f;
    for (int bin=0;bin<COG_N;++bin) g_cog.tab[bin]=25;
    for (int speed=-800;speed<=800;speed+=5) {
        g_enc.rpm=(float)speed;
        assert(fabsf(Cog_Comp()-0.025f)<0.000001f);
        M0_Param.cog_permille=500;
        assert(fabsf(Cog_Comp()-0.0125f)<0.000001f);
        M0_Param.cog_permille=1000;
    }
    g_enc.rpm=0;
    /* Exercise the periodic seam and signed phase lead without changing the table. */
    g_cog.tab[COG_N-1]=-25;g_enc.raw=0;
    assert(fabsf(Cog_Comp())<0.000001f);
    g_enc.rpm=30; assert(Cog_Comp()>0);
    g_enc.rpm=-30; assert(Cog_Comp()<0);
    M0_Param.cog_delay_us=0;assert(fabsf(Cog_Comp())<0.000001f);
    g_enc.rpm=0;
    test_coverage();
    return 0;
}
