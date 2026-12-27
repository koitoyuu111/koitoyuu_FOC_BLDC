/* Exercise production Speed PI with a delayed current and velocity model. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define __IO volatile
#include "moto_speed.c"
struct Moto_Param M0_Param;
Enc_Data_t g_enc;
SMO_t SMO;
uint8_t g_spd_div;
volatile uint8_t g_stop_reason;
void Moto_Set_State(enum Moto_State state) { M0_Param.State = state; }
float Enc_MechRadDir(float dir) {return 0;}
void Moto_Current_Loop(void) {}
static void init(float rpm) {
    memset(&M0_Param,0,sizeof M0_Param);
    M0_Param.Mode=Speed_Mode;
    M0_Param.cur_ang_src=CUR_ANG_ENC;
    M0_Param.enc_dir=1; M0_Param.Ts=0.00005f;
    M0_Param.spd_ref_f=rpm; M0_Param.spd_beta=.85f;
    M0_Param.spd_kp=.003f; M0_Param.spd_ki=.16f; M0_Param.spd_iq_max=1.2f;
    M0_Param.spd_integ=copysignf(.06f,rpm);
    g_enc.rpm=rpm;
}
int main(void) {
    /* 错误反馈与损坏的积分量必须经停机路径退出，不可继续输出。 */
    init(400);
    M0_Param.State = moto_Start;
    g_enc.rpm = NAN;
    Moto_Speed_PI(400.0f);
    assert(M0_Param.State == moto_Stop && g_stop_reason == 8u && !M0_Param.Iq_tgt);
    init(400);
    M0_Param.State = moto_Start;
    M0_Param.spd_integ = INFINITY;
    Moto_Speed_PI(400.0f);
    assert(M0_Param.State == moto_Stop && g_stop_reason == 8u && !M0_Param.Iq_tgt);
    init(400);
    M0_Param.State=moto_Start;M0_Param.spd_en=1;M0_Param.calib_ok=1;
    M0_Param.vofa_grp=3;M0_Param.spd_target_rpm=400;
    for(int i=0;i<10000;i++)Moto_Speed_Loop();
    assert(M0_Param.sweep_stable==5000);
    M0_Param.sweep_tick=1;
    for(int i=0;i<560000;i++){
        Moto_Speed_Loop();
        assert(M0_Param.spd_ref>=380 && M0_Param.spd_ref<=420);
        if(i==1000)assert(M0_Param.sweep_tick>1);
        if(i<559998)assert(M0_Param.sweep_tick);
    }
    assert(!M0_Param.sweep_tick && M0_Param.spd_ref==400);
    M0_Param.sweep_tick=1;M0_Param.vofa_grp=10;Moto_Speed_Loop();
    assert(!M0_Param.sweep_tick);
    for(int sign=-1;sign<=1;sign+=2) {
        for(int mode=0;mode<4;mode++) {
            init(sign*900);
            float ref=0;
            if(mode==1) M0_Param.ang_on=1;
            if(mode==2) M0_Param.cog_cal=1;
            if(mode==3) ref=sign*100;
            Moto_Speed_PI(ref);
            printf("guard %d %d %.8f\n",sign,mode,M0_Param.spd_integ);
        }
        for(int gain=40000;gain<=140000;gain+=20000){
            float v=sign*900, iq=sign*.06f, peak=0,reverse=0;
            init(v);
            int last=0;
            for(int i=0;i<2500;i++){
                Moto_Speed_PI(0);
                assert(fabsf(M0_Param.Iq_tgt)<=1.2f && fabsf(M0_Param.spd_integ)<=1.2f);
                peak=fmaxf(peak,fabsf(M0_Param.spd_integ));
                iq+=.39f*(M0_Param.Iq_tgt-iq);
                v+=.0001f*gain*(iq-.023f*fmaxf(-1,fminf(v/5,1))-.00004f*v);
                g_enc.rpm+=.15f*(v-g_enc.rpm);
                if(fabsf(g_enc.rpm)>5)last=i+1;
                reverse=fmaxf(reverse,-sign*v);
            }
            assert(last<2499);
            printf("sim %d %d %.1f %.3f %.2f\n", sign,gain,last*.1,peak,reverse);
        }
    }
}
