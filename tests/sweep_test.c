/* No hardware. Exercise the production encoder and speed PI, delayed first-order
 * 800 Hz current feedback and a simple mechanical load. */
#include <string.h>
#define main feedback_suite
#include "feedback/feedback.c"
#undef main
#include "moto_speed.c"
SMO_t SMO;
uint8_t g_spd_div;
void Moto_Current_Loop(void) {}
static void sweep(float gain,int sign,int active,int hz){
    const double pi=3.141592653589793, dt=.00005;
    double angle=0, vel=sign*400, cur=sign*.04, prev=cur, re=0,im=0, real=0,imag=0,peak=0;
    memset(&M0_Param,0,sizeof(M0_Param));
    M0_Param.Mode=Speed_Mode;M0_Param.spd_en=1;M0_Param.enc_dir=1;M0_Param.calib_ok=1;
    M0_Param.cur_ang_src=CUR_ANG_ENC;M0_Param.Ts=dt;M0_Param.spd_beta=.85f;
    M0_Param.spd_ref_f=vel;M0_Param.spd_integ=cur;M0_Param.Iq_tgt=cur;
    M0_Param.spd_kp=.003f;M0_Param.spd_ki=.16f;M0_Param.spd_iq_max=1.2f;
    Enc_SetEnabled(0); Enc_SetEnabled(1);Enc_SetLpfFc(280);Enc_Update();
    g_enc.fit_dir=1;g_enc.fit_ready=1;g_enc.fit_on=active;
    for(unsigned i=0;i<=ENC_FIT_N;i++)g_enc.fit_lut[i]=lround(.075*pi/180*1e6*sin(8*2*pi*i/ENC_FIT_N));
    acquire(0);
    for(int i=0;i<70000;i++){
        double p=2*pi*i*hz*dt;
        double measured=angle+.075*pi/180*sin(8*angle);
        uint32_t code=(uint32_t)(int32_t)lround(measured/(2*pi)*ENC_RES)&(ENC_RES-1);
        sample(code,DMA_ISR_TCIF3);
        if(i%2==0)Moto_Speed_PI(sign*400+20*sin(p));
        if(i>=10000){
            double v=g_enc.rpm-(active?g_enc.fit_delta:0);
            re+=v*sin(p);im+=v*cos(p);real+=vel*sin(p);imag+=vel*cos(p);
            peak=fmax(peak,fabs(M0_Param.Iq_tgt));
        }
        cur+=(1-exp(-2*pi*800*dt))*(prev-cur);
        prev=M0_Param.Iq_tgt;
        vel+=dt*gain*(cur-.0001*vel);
        angle+=dt*vel*pi/30;
    }
    assert(peak<1.2 && Enc_IsHealthy() && g_enc.fit_on==active);
    printf("%.0f,%d,%d,%d,%.5f,%.3f,%.5f,%.3f,%.5f\n",gain,sign,active,hz,
     hypot(re,im)/600000,atan2(im,re)*180/pi,hypot(real,imag)/600000,atan2(imag,real)*180/pi,peak);
}
static void export_trial(void){
    const double pi=3.141592653589793,dt=.00005;
    double vel=400,cur=.04,prev=cur,angle=0;
    memset(&M0_Param,0,sizeof M0_Param);
    M0_Param.Mode=Speed_Mode;M0_Param.State=moto_Start;M0_Param.spd_en=1;M0_Param.enc_dir=1;
    M0_Param.calib_ok=1;M0_Param.vofa_grp=3;M0_Param.spd_target_rpm=400;
    M0_Param.cur_ang_src=CUR_ANG_ENC;M0_Param.Ts=dt;M0_Param.spd_beta=.85f;
    M0_Param.spd_ref_f=400;M0_Param.spd_integ=cur;M0_Param.Iq_tgt=cur;
    M0_Param.spd_kp=.003f;M0_Param.spd_ki=.16f;M0_Param.spd_iq_max=1.2f;
    Enc_SetEnabled(1);Enc_SetLpfFc(280);Enc_Update();acquire(0);
    puts("time_s,目标转速 (RPM),实测转速 (RPM),实际给定转速 (RPM),Iq目标 (A),Iq实测 (A),速度环积分 (A),速度环Kp (A/rpm),速度环Ki (A/(rpm·s)),电压矢量|U| (V),Iq限幅 (A),速度外环使能,转速低通fc (Hz)");
    for(int i=0;i<600000;i++){
        uint32_t code=(uint32_t)lround(angle/(2*pi)*ENC_RES)&(ENC_RES-1);
        sample(code,DMA_ISR_TCIF3);
        if(i==20000){assert(M0_Param.sweep_stable==5000);M0_Param.sweep_tick=1;}
        Moto_Speed_Loop();
        if(i%4==3)printf("%.6f,400,%.5f,%.5f,%.5f,%.5f,%.6f,.003,.16,0,1.2,1,280\n",i*dt,g_enc.rpm,M0_Param.spd_ref,M0_Param.Iq_tgt,cur,M0_Param.spd_integ);
        cur+=(1-exp(-2*pi*800*dt))*(prev-cur);prev=M0_Param.Iq_tgt;
        vel+=dt*100000*(cur-.0001*vel);angle+=dt*vel*pi/30;
    }
    assert(!M0_Param.sweep_tick);
}
int main(int argc,char **argv){
    if(argc==2 && !strcmp(argv[1],"--capture")){export_trial();return 0;}
    puts("gain,sign,fit,hz,feedback_gain,phase_deg,shaft_gain,shaft_phase_deg,peak_Iq_cmd");
    for(int g=80000;g<=120000;g+=20000)
      for(int s=-1;s<=1;s+=2)
        for(int on=0;on<=1;on++) {
          for(int k=2;k<=160;k+=2)sweep(g,s,on,k);
          for(int k=170;k<=300;k+=10)sweep(g,s,on,k);
        }
}
