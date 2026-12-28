/* Production decoder, VOFA_Poll, dispatcher and calibration with fake peripherals. */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <string.h>
#define __IO volatile
static unsigned mask_state;
static unsigned locks;
#define __get_PRIMASK() mask_state
#define __disable_irq() (locks++, mask_state = 1)
#define __set_PRIMASK(x) (mask_state = (x))
typedef enum { HAL_OK, HAL_ERROR } HAL_StatusTypeDef;
static uint32_t ticks;
uint32_t HAL_GetTick(void) { return ticks; }
static struct {uint32_t JDR2;} fake_adc;
#define ADC1 (&fake_adc)
#include "vofa.c"
#define TUNE_SIM
#include "vofa_cmd.c"
Cog_Data g_cog;
#include "Calib.c"

static uint8_t healthy = 1, offset_ready = 1;
static unsigned clears, saves, erases, engagements;
static char reply[152];
volatile uint32_t g_adc_sequences;
volatile uint8_t g_init_step;
uint8_t Stspin_ErrorStep, Stspin_Powmng, Stspin_AfterStatus;
uint32_t Moto_HardwareFlags(void) { return 4095u; }
static Comm_RxByteFn receive;
struct Moto_Param M0_Param;
Enc_Data_t g_enc;
volatile uint8_t g_stop_reason;
uint8_t g_enc_dir_lock, Stspin_LiveStatus;
float g_sl_spd_ref, g_smo_pll_kp, g_smo_pll_ki;
float g_sl_align_off;
uint16_t g_sl_settle;
void CommUsb_Init(void) {}
void CommUsb_SetRxHandler(Comm_RxByteFn fn) { receive = fn; }
void CommUsb_Poll(void) {}
uint8_t CommUsb_Tx(const uint8_t *p, uint16_t n)
{
    assert(n < sizeof(reply) && !mask_state);
    memcpy(reply, p, n);
    reply[n] = 0;
    return 1;
}
void Moto_Set_State(enum Moto_State x) { M0_Param.State = x; }
void Moto_Set_Mode(enum Moto_Mode x)
{
    Moto_Set_State(moto_Stop);
    M0_Param.Mode = x;
    if (x == Speed_Mode || x == Position_Mode || x == MIT_Mode) M0_Param.cur_ang_src = CUR_ANG_ENC;
}
uint8_t Moto_CurrentOffsetReady(void) { return offset_ready; }
uint8_t Moto_ConfirmStopped(void) { return M0_Param.State == moto_Stop; }
static uint8_t damping,valid_cog;
uint8_t Cog_IsValid(void){return valid_cog;}
uint8_t Moto_Current_SetDamping(uint8_t x){damping=x;return 1;}
uint8_t Moto_Current_GetDamping(void){return damping;}
#include "moto_trace.inc"
void Moto_Current_Reset(void) {Trace_Interrupted();}
void Moto_Current_ClearInteg(void) {}
void Moto_Current_SetBandwidth(float hz) {}
void Moto_OpenLoop_Reset(void) {}
void Moto_Calib_Restart(void) { Moto_Set_State(moto_Calib); }
uint8_t Moto_BiasReady(void) { return 0u; }
void Moto_Identify_Abort(void) {}
void Moto_Identify_Start(void) { Moto_Set_Mode(Identify_Mode); Moto_Set_State(moto_Start); }
uint8_t Moto_SL_Engage(void) { engagements++; return 1; }
void Moto_SL_Reset(void) {}
void SMO_Reset(void) {}
void Cog_Abort(void) {}
void Cog_StartAuto(uint8_t spin) {}
uint8_t Cog_AutoBusy(void) { return 0; }
uint8_t Cog_Erase(void) { assert(Moto_ConfirmStopped()); erases++; return 1; }
uint8_t Calib_Save(void) { assert(Moto_ConfirmStopped()); saves++; return 1; }
uint8_t Calib_Erase(void) { assert(Moto_ConfirmStopped()); erases++; return 1; }
uint8_t Enc_IsHealthy(void) { return healthy; }
void Enc_SetEnabled(uint8_t en) { healthy = en; }
float Enc_MechRadDir(float dir) { return 0.25f; }
static float lpf=500;
void Enc_SetLpfFc(float hz) {lpf=hz;}
float Enc_GetLpfFc(void){return lpf;}
void SMO_SetParams(float rs,float ls){}
float _my_sinf(float x) { return sinf(x); }
float _my_cosf(float x) { return cosf(x); }
HAL_StatusTypeDef Stspin_ClearFault(void)
{
    assert(Moto_ConfirmStopped() && !mask_state);
    clears++;
    return HAL_OK;
}
HAL_StatusTypeDef Stspin_ReadReg(uint8_t reg, uint8_t *v) { *v = 0; return HAL_OK; }

static void feed(uint8_t cmd, float val, int first, int end, Comm_RxByteFn fn)
{
    uint8_t bytes[7] = {0xff, 0xfe, cmd};
    memcpy(bytes+3, &val, 4);
    for (int i = first; i < end; ++i) fn(bytes[i]);
}
static void push(uint8_t cmd, float val) { feed(cmd, val, 0, 7, receive); }
static void cmd(uint8_t id, float v) { push(id, v); VOFA_Poll(); assert(!mask_state); }
static void expect(uint8_t id, float v)
{
    uint8_t got; float f;
    assert(Vofa_ProtoTakeCmd(&got, &f) && got == id && f == v);
}
int main(void)
{
    VOFA_Init();
    assert(receive);
    VOFA_Poll();
    assert(locks == 0);
    s_tx_ready=1; s_div_cnt=2;
    VOFA_DiscardPendingSample();
    assert(s_tx_ready==0xFF && s_div_cnt==0);
    cmd(CMD_DRIVER_REINIT,0); assert(!VOFA_ReinitReq);
    M0_Param.State=moto_Start;
    cmd(CMD_DRIVER_REINIT,1); assert(!VOFA_ReinitReq);
    M0_Param.State=moto_Stop;
    cmd(CMD_DRIVER_REINIT,1); assert(VOFA_ReinitReq);
    VOFA_ReinitReq=0;
    for (int split = 0; split < 7; ++split)
    {
        push(0x15, 100);
        feed(0x15, 200, 0, split, receive);
        expect(0x15, 100);
        assert(!Vofa_ProtoTakeCmd(NULL,NULL));
        feed(0x15, 200, split, 7, receive);
        expect(0x15, 200);
    }
    feed(0x15, -21, 0, 4, receive);
    feed(0x20, 1, 0, 7, Vofa_ProtoRxUartByte);
    feed(0x15, -21, 4, 7, receive);
    expect(0x20, 1);
    expect(0x15, -21);
    for (int i = 0; i < 128; i++) push(0x15, i), expect(0x15, i);
    push(0x56, INFINITY); push(0x21, NAN);
    assert(!Vofa_ProtoTakeCmd(NULL,NULL));
    for (int i = 0; i < VOFA_QUEUE_CAPACITY+1; i++) push(0x01, 0);
    assert(Vofa_ProtoStopPending() == CMD_STOP && g_vofa_proto.overflow == 1);
    push(CMD_EMERGENCY, NAN); push(CMD_STOP, 0); push(CMD_START, 0);
    assert(Vofa_ProtoStopPending() == CMD_EMERGENCY);
    VOFA_Poll();
    assert(!Vofa_ProtoTakeCmd(NULL,NULL) && !clears);
    cmd(CMD_DIAG_QUERY,1); assert(VOFA_DiagReq);
    cmd(CMD_DRIVER_REINIT,1); assert(!VOFA_ReinitReq && s_estop);
    cmd(0x04, 0); cmd(0x01, 0); cmd(0x54, 0); cmd(0x5d, 0);
    assert(M0_Param.State == moto_Stop && !Calib_AutoBusy());
    cmd(0x03, 0);
    cmd(0x50, 1); cmd(0x39, 1);
    assert(!saves && !erases);
    cmd(0x04, 0); push(0x08, 0); push(0x01, 0);
    VOFA_Poll(); VOFA_Poll();
    assert(M0_Param.State == moto_Stop && M0_Param.Mode == IDLE_Mode);
    cmd(0x56, 0.1f); cmd(0x50, 1);
    assert(saves == 1);
    cmd(0x66, 0); cmd(0x01, 0);
    M0_Param.cur_ang_src = CUR_ANG_SMO;
    M0_Param.smo_en = 1;
    cmd(CMD_SMO_EN, 0); cmd(CMD_SMO_ZERO, 0);
    assert(M0_Param.smo_en && !M0_Param.smo_cal_on);
    cmd(CMD_IF_RPM, -210);
    assert(M0_Param.if_target_rpm == -210 && M0_Param.spd_target_rpm == -210);
    cmd(CMD_OL_RPM, 0);
    assert(!M0_Param.if_target_rpm && !M0_Param.spd_target_rpm && !mask_state);
    cmd(0x02, 0);
    assert(Moto_ConfirmStopped() && M0_Param.cur_ang_src == CUR_ANG_OL);
    cmd(0x07, 0);
    assert(M0_Param.cur_ang_src == CUR_ANG_ENC);
    push(0x08, 0); push(0x01, 0);
    VOFA_Poll(); assert(M0_Param.Mode == Speed_Mode && M0_Param.State == moto_Stop);
    VOFA_Poll(); assert(M0_Param.State == moto_Start);
    g_stop_reason = 0u;
    g_adc_sequences = 0xffffffffu;
    fake_adc.JDR2 = 1418;
    cmd(0x6f, 999999);
    assert(!strcmp(reply, "\n@4310,999999,3,2,4095,0,0,0,0,0,0,4294967295,0,1418\n"));
    cmd(0x6e, 999999); assert(!strcmp(reply, "\n@4310,999999,3,2\n"));
    cmd(0x61, 1); cmd(0x67, 0); assert(!clears && !engagements);
    cmd(0x05, 0); assert(M0_Param.State == moto_Start);
    cmd(0x39, 1); assert(erases == 1 && Moto_ConfirmStopped());
    cmd(0x61, 1); assert(clears == 1);
    cmd(0x6e, 1); assert(!strcmp(reply, "\n@4310,1,3,0\n"));
    cmd(0x6e, 0.5f); assert(!strcmp(reply, "\n@4310,1,3,0\n"));
    cmd(0x07, 0); cmd(0x20, 2); cmd(0x21, -2);
    assert(M0_Param.Id_tgt == CUR_TGT_MAX_A && M0_Param.Iq_tgt == -CUR_TGT_MAX_A);
    {
        struct Moto_Param saved=M0_Param;
        cmd(9,0); M0_Param.Id_tgt=M0_Param.Iq_tgt=0;
        cmd(0x20,1);cmd(0x21,1);
        assert(!M0_Param.Id_tgt && !M0_Param.Iq_tgt);
        cmd(0xd0,900);cmd(0xd1,.7f);cmd(0xd2,1);cmd(0xd3,3);
        assert(M0_Param.pos_acc==900 && M0_Param.servo.ff==.7f && M0_Param.servo.s_curve && !M0_Param.servo.fit);
        cmd(0xd4,360);assert(!M0_Param.servo.pending);
        cmd(0x57,1);assert(M0_Param.servo.pending==1);cmd(2,0);assert(!M0_Param.servo.pending);
        cmd(0x31,11);M0_Param.State=moto_Start;M0_Param.servo.phase=5;
        cmd(0xd1,0);cmd(0xd6,91);assert(!M0_Param.servo.pending && M0_Param.servo.ff==.7f);
        cmd(0xd6,30);assert(M0_Param.servo.pending==4);
        cmd(0x77,256+202);assert(strstr(reply,"253,202,30901,"));
        M0_Param=saved;
    }
    cmd(CMD_VOFA_GRP, 8); assert(M0_Param.vofa_grp == VOFA_GRP_IDENTIFY);
    cmd(CMD_VOFA_GRP, 99); assert(M0_Param.vofa_grp == VOFA_GRP_HANDOFF);
    cmd(CMD_VOFA_GRP, 9); assert(M0_Param.vofa_grp == VOFA_GRP_COMPARE);
    {
        struct Moto_Param old=M0_Param;
        M0_Param.State=moto_Stop; M0_Param.calib_ok=1;
        cmd(CMD_COG_EN,1); assert(!M0_Param.cog_en);
        valid_cog=1;
        cmd(CMD_COG_EN,0.7f); assert(!M0_Param.cog_en);
        cmd(CMD_COG_EN,1); assert(M0_Param.cog_en);
        cmd(CMD_COG_EN,0); assert(!M0_Param.cog_en);
        cmd(CMD_CUR_DAMPING,1); assert(damping);
        M0_Param.Mode=Current_Mode; M0_Param.cur_ang_src=CUR_ANG_ENC;
        cmd(CMD_TRACE_ARM,1); assert(s_trace_state==TRACE_IDLE);
        M0_Param.State=moto_Start;
        cmd(CMD_CUR_DAMPING,0); assert(damping);
        cmd(CMD_TRACE_ARM,1); assert(s_trace_state==TRACE_ARMED);
        for(int i=0;i<400;i++)Trace_Sample((float)i,0);
        M0_Param.Id_tgt+=0.5f;
        for(int i=400;i<560;i++)Trace_Sample((float)i,1);
        assert(s_trace_state==TRACE_READY);
        {
            uint32_t words[13]={0};
            damping=0;M0_Param.cog_en=1;
            assert(Trace_Page(193,words) && words[8]==1 && words[4]==TRACE_READY);
            assert(Trace_Page(0,words) && words[8]==2 && words[5]==192);
            assert(!Trace_Page(194,words));
            M0_Param.cog_en=0;
        }
        cmd(CMD_TRACE_READ,256); puts(reply);
        cmd(CMD_TRACE_READ,257); puts(reply);
        cmd(CMD_TRACE_READ,448); puts(reply);
        cmd(CMD_TRACE_ARM,0);assert(s_trace_state==TRACE_IDLE);
        assert(!Trace_Page(1,(uint32_t[13]){0}));
        Trace_Arm(1);
        M0_Param.Iq_tgt=0;
        Trace_Sample(0,1);
        assert(s_trace_state==TRACE_ACTIVE);
        Moto_Current_Reset();
        assert(s_trace_state==TRACE_ABORT);
        assert(!Trace_Page(1,(uint32_t[13]){0}));
        Trace_Arm(1);
        M0_Param.Iq_tgt=-0.1f;
        for(int i=0;i<192;i++)Trace_Sample(0,1);
        assert(s_trace_state==TRACE_READY && trace_pre==0);
        Moto_Current_Reset();
        assert(s_trace_state==TRACE_READY);
        Trace_Arm(0);
        M0_Param=old;
    }
    cmd(CMD_VOFA_GRP, 3); assert(M0_Param.vofa_grp == VOFA_GRP_SPD);
    healthy = 0; cmd(0x01, 0); assert(Moto_ConfirmStopped());
    healthy = 1; offset_ready = 0; cmd(0x01, 0); assert(Moto_ConfirmStopped());
    offset_ready = 1; cmd(0x01, 0); assert(M0_Param.State == moto_Start);
    push(0x15, 250); push(0x02, 0); push(0x01, 0); VOFA_Poll(); VOFA_Poll();
    assert(Moto_ConfirmStopped() && clears == 1);
    /* A START split across a STOP barrier must not re-arm the drive. */
    for (int i = 1; i < 7; ++i) {
        push(0x02, 0);
        feed(0x01, 0, 0, i, receive);
        VOFA_Poll();
        feed(0x01, 0, i, 7, receive);
        VOFA_Poll();
        assert(Moto_ConfirmStopped());
    }
    /* Never discard a split emergency just because a stop is pending. */
    push(0x02, 0);
    feed(0xff, 0, 0, 5, receive);
    VOFA_Poll();
    feed(0xff, 0, 5, 7, receive);
    VOFA_Poll();
    cmd(0x01, 0);
    assert(Moto_ConfirmStopped() && g_stop_reason == 2);
    cmd(0x03, 0);
    cmd(0x05, 0); cmd(0x01, 0); assert(M0_Param.State == moto_Calib);
    cmd(0x02, 0); g_enc_dir_lock = 1;
    cmd(0x54, 0); assert(Calib_AutoBusy());
    cmd(0x5f, 1); assert(!g_enc_dir_lock);
    ticks += 350; Calib_AutoPoll(); Calib_AutoPoll();
    assert(M0_Param.State == moto_Start);
    g_enc.losses++; Calib_AutoPoll();
    assert(!Calib_AutoBusy() && Moto_ConfirmStopped() && g_enc_dir_lock);
    {
        float v[TUNE_TOTAL]={0};
        uint32_t tag;
        /* Exercise the real 7-byte parser, including staged writes and flash failures. */
#define RW(i,key,lo,hi,flag) v[i]=(float)(lo);
#define RO(i,key)
#include "tune.def"
#undef RW
#undef RO
        v[0]=5;v[1]=0.25f;v[2]=0.001f;v[10]=480;v[24]=24;
        Tune_Apply(v);
        cmd(0x70,128);
        assert(!strncmp(reply,"\n@4310,1,254,0,30901,",21));
        puts(reply);
        tag=Tune_Tag(v);
        cmd(0x71,(float)tag);
        assert(tune_tx==1);
        cmd(0x8a,500);assert(M0_Param.pos_kp==480);
        v[10]=500;
        cmd(0x72,(float)Tune_Tag(v));
        assert(!tune_code && M0_Param.pos_kp==500 && !tune_slot);
        tag=Tune_Tag(v);
        cmd(0x74,(float)(tag^0x4310a5));assert(!tune_slot);
        cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
        assert(tune_slot==61 && tune_seq==1 && Tune_Check(Tune_Page(61)));
        cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
        assert(tune_seq==1);
        cmd(0x71,(float)tag);cmd(0x8a,8000);
        cmd(0x72,(float)Tune_Tag(tune_stage));
        assert(tune_code==3 && M0_Param.pos_kp==500);
        cmd(0x71,(float)tag);cmd(0x8a,600);ticks+=3100;
        cmd(0x72,(float)Tune_Tag(tune_stage));
        assert(M0_Param.pos_kp==500 && !tune_tx);
        M0_Param.State=moto_Start;cmd(0x73,(float)tag);assert(tune_code==1 && !tune_tx);
        cmd(2,0);cmd(0x59,650);Tune_Read(v);tag=Tune_Tag(v);
        tune_fail=1;cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
        assert(tune_code==4 && !Tune_Check(Tune_Page(62)));
        Tune_Load();assert(M0_Param.pos_kp==500 && tune_slot==61);
        tune_fail=0;cmd(0x59,650);
        cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
        assert(tune_slot==62 && tune_seq==2);
        M0_Param.pos_kp=100;Tune_Load();assert(M0_Param.pos_kp==650);
        tune_sim[1].crc^=1;Tune_Load();assert(M0_Param.pos_kp==500);
        {
            TuneRecord30 old={0};
            TuneRecord untouched;
            old.magic=TUNE_MAGIC; old.version=30000u; old.seq=7;
            memcpy(old.values,v,sizeof(old.values));
            old.values[0]=9.0f; old.values[1]=0.35f; old.values[10]=777.0f;
            old.values[25]=2; old.values[26]=3; old.values[28]=0.002f;
            old.crc=Tune_Crc(&old,128); old.seal=~old.seq;
            memcpy(&tune_sim[1],&old,sizeof(old));
            untouched=tune_sim[1];
            Tune_Load();
            assert(tune_legacy && tune_seq==7 && tune_slot==62 && M0_Param.pos_kp==777);
            assert(M0_Param.cur_kp==9 && M0_Param.cur_ki==0.35f && M0_Param.spd_beta==1);
            assert(fabsf(M0_Param.cur_bw-716.197f)<0.01f);
            assert(!memcmp(&untouched,&tune_sim[1],sizeof(untouched)));
            cmd(0x70,128); assert((tune_flags & 14u)==10u);
            Tune_Read(v); tag=Tune_Tag(v);
            cmd(0x71,(float)tag);cmd(0x99,4);cmd(0x72,(float)Tune_Tag(tune_stage));
            assert(tune_code==3 && M0_Param.low_gain==2);
            tune_fail=1;cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
            assert(tune_code==4); Tune_Load();assert(tune_legacy && tune_slot==62);
            tune_fail=0;cmd(0x73,(float)tag);cmd(0x74,(float)(tag^0x4310a5));
            assert(!tune_legacy && tune_slot==61 && tune_seq==8 && Tune_Check(&tune_sim[0]));
            assert(!memcmp(&untouched,&tune_sim[1],sizeof(untouched)));
            Tune_Load();assert(!tune_legacy && tune_seq==8);
            tune_sim[0].crc^=1;Tune_Load();assert(tune_legacy && tune_seq==7);
            old.crc^=1;memcpy(&tune_sim[1],&old,sizeof(old));Tune_Load();assert(!tune_slot);
            old.values[28]=0;old.crc=Tune_Crc(&old,128);
            memcpy(&tune_sim[1],&old,sizeof(old));Tune_Load();assert(!tune_slot);
            puts("PASS 3.0 migration, reserved fields, explicit commit and power loss");
        }
        puts("PASS RAM staging, range, stop, expiry, durable slots, interrupted flash, CRC fallback");
    }
    {
        float cf[14]={.21f,-.2f,.005f,.07f,0,.002f,.003f,0,.001f,0,0,.001f,.002f,0};
        uint32_t tag=Fit_Tag(cf), old=tune_seq;
        M0_Param.State=moto_Stop; M0_Param.enc_dir=1; M0_Param.calib_ok=1;
        cmd(0xc0,512*1024+200);
        assert(M0_Param.cog_permille==512 && M0_Param.cog_delay_us==200);
        M0_Param.State=moto_Start; cmd(0xc0,0);assert(M0_Param.cog_permille==512);
        M0_Param.State=moto_Stop;cmd(0xc0,1023);assert(M0_Param.cog_delay_us==200);
        cmd(0xb0,tag);cmd(0xb2,0);cmd(0xbf,tag^0x3510au);
        assert(fit_error && !g_enc.fit_ready);
        cmd(0xb0,tag);
        for(int j=0;j<14;j++)cmd(0xb1+j,cf[j]);
        cmd(0xbf,tag^0x3510au);
        assert(!fit_error && g_enc.fit_ready && !g_enc.fit_on && !fit_page);
        assert(g_enc.fit_lut[0]==g_enc.fit_lut[ENC_FIT_N]);
        assert(!Fit_Valid((float[14]){[12]=0.03f}));
        for(unsigned page=194;page<=197;page++){
            uint32_t w[13]={0};w[2]=page; Fit_Status(w);
            assert(w[3]==30901 && w[11]==tag);
            assert(!memcmp(w+7,cf+4*(page-194),page==197?8:16));
        }
        { uint32_t w[13]={0};Fit_Health(w);assert(w[6]==g_enc.accepted && (w[4]&1));
          Fit_CogStatus(w);assert(w[11]==512*1024+200);
          healthy=g_enc.en=1;g_enc.missed=0;
          cmd(0xc1,99);assert(enc_test_state==1);
          ticks+=800;g_enc.accepted+=16000;Vofa_EncoderTestPoll();
          w[2]=201; Fit_TestReply(w);assert(w[3]==99 && (w[4]>>8)==2);
          cmd(0xc1,100);g_enc.timeout++;ticks+=801;g_enc.accepted+=16000;
          Vofa_EncoderTestPoll();assert(enc_test_state==3);
          cmd(0xc1,101);ticks+=801;Vofa_EncoderTestPoll();assert(enc_test_state==3);
          cmd(0xc1,102);M0_Param.State=moto_Start;Vofa_EncoderTestPoll();
          assert(enc_test_state==3);cmd(0xc1,103);assert(enc_test_token==102);
          M0_Param.State=moto_Stop;
        }
        cmd(0x7e,1);assert(g_enc.fit_on);
        M0_Param.State=moto_Start;cmd(0x7e,3);assert(fit_error && g_enc.fit_on);
        M0_Param.State=moto_Stop;
        cmd(0x7f,tag^0x571abcu);assert(!fit_page);
        cmd(0x7e,4);cmd(0x7f,tag^0x571abcu);assert(fit_page==59&&Fit_Match());
        cmd(0x7e,3);assert(!g_enc.fit_ready);
        tune_fail=1;cmd(0x7e,4);cmd(0x7f,Fit_Tag(fit_ram)^0x571abcu);assert(fit_error==4);
        tune_fail=0;Fit_Load();assert(g_enc.fit_ready&&!g_enc.fit_on && Fit_Tag(fit_ram)==tag);
        cmd(0xb0,tag);ticks+=2001;cmd(0xb1,.1);assert(fit_error==2);
        cmd(0x7e,3);cmd(0x7e,4);cmd(0x7f,Fit_Tag(fit_ram)^0x571abcu);
        Fit_Load();assert(!g_enc.fit_ready&&fit_page==60 && tune_seq==old);
        fit_sim[1].crc^=1;Fit_Load();assert(g_enc.fit_ready&&fit_page==59);
        assert(!Fit_Valid((float[14]){.6f,.6f,0,0}));
        M0_Param.enc_dir=-1;Fit_Load();assert(!g_enc.fit_ready);
        { FitLegacy r={FIT_MAGIC,10,{.1f,.1f,.01f,.03f},1,1,0,~10u};
          r.crc=Tune_Crc(&r,32);
          memset(fit_sim,0xff,sizeof fit_sim);memcpy(fit_sim,&r,sizeof r);
          M0_Param.enc_dir=1;Fit_Load();
          assert(fit_seq==10 && fit_ram[3]==.03f && fit_ram[4]==0 && Fit_Match());
          assert(!g_enc.fit_on && g_enc.fit_ready);
        }
        cmd(0xa0,23089);assert(!M0_Param.sweep_tick);
        M0_Param.State=moto_Start;M0_Param.Mode=Speed_Mode;M0_Param.spd_en=1;
        M0_Param.vofa_grp=3;M0_Param.spd_target_rpm=400;M0_Param.cur_ang_src=CUR_ANG_ENC;
        M0_Param.cog_en=M0_Param.cog_cal=M0_Param.ang_on=0;healthy=1;
        M0_Param.sweep_stable=0;cmd(0xa0,23089);assert(!M0_Param.sweep_tick);
        M0_Param.sweep_stable=5000;cmd(0xa0,23089);assert(M0_Param.sweep_tick==1);
        cmd(0xa0,0);assert(!M0_Param.sweep_tick && !M0_Param.sweep_stable);
        puts("PASS encoder RAM / switch / stop guard / reload / dual-page CRC recovery");
    }
    {
        uint32_t w[13]={0};
        M0_Param.State=moto_Stop;
        M0_Param.calib_ok=1; healthy=valid_cog=1;
        M0_Param.enc_dir=1; M0_Param.theta_off=.125f;
        M0_Param.servo.ff=0;
        Comp_Status(w);
        CompConfig c={15,.88f,850,420};
        cmd(0xc2,w[10]); cmd(0xc3,15); cmd(0xc4,.88f);
        cmd(0xc5,850); cmd(0xc6,420); cmd(0xc7,Comp_Tag(&c)^0x361001u);
        assert(!comp_code && M0_Param.servo.ff==.88f && M0_Param.cog_en && g_enc.fit_on && M0_Param.servo.fit==3);
        cmd(0xc8,Comp_Tag(&c));ticks+=3001;cmd(0xc9,Comp_Tag(&c)^0x361002u);
        assert(comp_code==2);
        cmd(0xc8,Comp_Tag(&c));cmd(0xc9,Comp_Tag(&c)^0x361002u);
        assert(!comp_code && Tune_Sections()==RECORD_COMP);
        M0_Param.servo.ff=0; M0_Param.cog_en=0; Tune_Load();Comp_Status(w);
        assert((w[4]&7)==7 && M0_Param.servo.ff==.88f && M0_Param.cog_en && g_enc.fit_on);
        M0_Param.servo.ff=.5f;
        tune_fail=1; Comp_Status(w); cmd(0xc8,w[10]);cmd(0xc9,w[10]^0x361002u);
        assert(comp_code==4);tune_fail=0;Tune_Load();assert(M0_Param.servo.ff==.88f);
        M0_Param.enc_dir=-1;Tune_Load();assert(!M0_Param.cog_en && !g_enc.fit_on && !M0_Param.servo.fit);
        M0_Param.State=moto_Start;cmd(0xc2,0);assert(comp_code==1);
        M0_Param.Mode=Current_Mode;M0_Param.cur_ang_src=CUR_ANG_ENC;
        M0_Param.Id_tgt=M0_Param.Iq_tgt=M0_Param.Id=M0_Param.Iq=g_enc.rpm=0;
        M0_Param.vofa_grp=2;Trace_Arm(0);cmd(0xd7,13825);assert(s_pulse);
        for(int i=0;i<192;i++) {
            float d=Trace_IdTarget();
            assert(d==(i<32?0:.3f));Trace_Sample(d,0);
        }
        assert(!s_pulse && Trace_IdTarget()==0 && trace_pre==32 && s_trace_state==TRACE_READY);
        M0_Param.Mode=Speed_Mode;M0_Param.vofa_grp=9;
        M0_Param.spd_target_rpm=200;g_enc.rpm=-200;
        cmd(0xd8,13826);assert(M0_Param.cog_test_ticks==BENCH_COG_HALF*2);
        cmd(0x37,0);assert(!M0_Param.cog_test_ticks);
        puts("PASS compensation transaction, recovery, pulse, compare");
    }
    cmd(CMD_STOP,0); cmd(CMD_IDLE,0);
    M0_Param.calib_ok=healthy=offset_ready=1; M0_Param.spd_iq_max=1.2f;
    M0_Param.cog_cal=M0_Param.smo_cal_on=0; g_enc.rpm=0;
    cmd(0x31,12);cmd(0x0a,0);assert(M0_Param.Mode!=MIT_Mode);
    cmd(0x0a,.1f);assert(M0_Param.Mode==MIT_Mode && M0_Param.State==moto_Stop);
    cmd(0x01,0);assert(M0_Param.mit.phase==MIT_WAIT && M0_Param.mit.tag==3);
    cmd(0xe0,3);cmd(0xe2,0);cmd(0xe6,3);assert(M0_Param.mit.phase==MIT_WAIT);
    for(int trial=0;trial<4;trial++) {
        cmd(0xe0,3);cmd(0xe1,trial==0?1.2f:.1f);cmd(0xe2,0);cmd(0xe3,.3f);
        cmd(0xe4,.01f);cmd(0xe5,0);
        if(trial==1)ticks+=101;
        cmd(0xe6,trial==2?1:3);assert(M0_Param.mit.phase==(trial==3?MIT_ACTIVE:MIT_WAIT));
    }
    assert(M0_Param.mit.tag==4 && M0_Param.mit.ticks_left==10000);
    cmd(0x77,256+205);assert(strstr(reply,"253,205,30901,"));
    cmd(CMD_STOP,0);assert(M0_Param.State==moto_Stop);
    puts("PASS MIT command transaction, range, timeout, stale tag and stop");
    M0_Param.Mode=Speed_Mode; M0_Param.State=moto_Start;
    M0_Param.cur_ang_src=CUR_ANG_ENC; M0_Param.smo_en=1;
    M0_Param.spd_en=1; M0_Param.Iq_tgt=.31f; M0_Param.spd_target_rpm=200;
    M0_Param.spd_integ=.03f;
    cmd(0x32,1);assert(M0_Param.State==moto_Start && M0_Param.spd_integ==.03f);
    cmd(0x5c,1);assert(!M0_Param.smo_cal_on && VOFA_CalibResult==44);
    cmd(0x32,0);assert(!M0_Param.spd_en && !M0_Param.Iq_tgt && !M0_Param.spd_target_rpm && M0_Param.State==moto_Stop);
    M0_Param.Mode=SL_Speed_Mode;M0_Param.cur_ang_src=CUR_ANG_SMO;M0_Param.spd_integ=.03f;
    cmd(0x32,1);assert(M0_Param.spd_integ==.03f && !M0_Param.spd_en);
    cmd(0x64,600);cmd(0x15,-601);assert(M0_Param.spd_target_rpm==600 && VOFA_CalibResult==42);
    cmd(0x15,-600);cmd(0x64,601);assert(M0_Param.if_target_rpm==-600 && M0_Param.spd_target_rpm==-600);
    puts("PASS: protocol, split frames, overflow, stop priority, command gates, query, calibration");
    return 0;
}
