/* Host harness. Production BootProto and STSPIN drivers, no USB or MCU access. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "boot.h"
#include "boot_param.h"

static uint32_t ms;
uint32_t HAL_GetTick(void) { return ms; }
static uint8_t reject, response;
static uint32_t crc;
static int fail_commit;
static char line[64];
void BootUsb_Send(const uint8_t *p, uint16_t n) { assert(n<64); memcpy(line,p,n); line[n]=0; }
void BootUsb_SendByte(uint8_t b) { response=b; }
uint8_t BootApp_RejectReason(void) { return reject; }
int BootFlash_EraseApp(uint32_t n) { assert(n==8); return BOOT_OK; }
int BootFlash_Write(uint32_t addr, const uint8_t *p, uint32_t n) { return BOOT_OK; }
uint32_t BootCrc32_Calc(uint32_t base,uint32_t n) { assert(n==8); return crc; }
uint32_t BootCrc32_Update(uint32_t c,const uint8_t *p,uint32_t n) { return c; }
int BootParam_CommitFw(uint32_t n,uint32_t c) { return fail_commit ? -1 : BOOT_OK; }
#include "boot_proto.c"

typedef enum {HAL_OK, HAL_ERROR, HAL_BUSY, HAL_TIMEOUT} HAL_StatusTypeDef;
static struct { uint32_t IDR; } gpio;
#define GPIOE (&gpio)
#define GPIO_PIN_14 0x4000
#define GPIO_PIN_15 0x8000
#define I2C_MEMADD_SIZE_8BIT 1
#define __HAL_I2C_ENABLE(x) ((void)0)
static int hi2c3, failures, ignore_power;
static uint8_t regmap[256];
static int slow, write_faults, power_writes, late_status, final_check, lose_unlock;
static HAL_StatusTypeDef latency(int wait) {
    assert(wait>0 && wait<=50);
    ms += slow<wait ? slow:wait;
    return slow<wait ? HAL_OK:HAL_TIMEOUT;
}
static void HAL_Delay(uint32_t n) { ms+=n; }
static HAL_StatusTypeDef HAL_I2C_Mem_Read(int *p,int a,uint8_t r,int k,uint8_t *v,int n,int wait)
{
    if (latency(wait)!=HAL_OK) return HAL_TIMEOUT;
    if (r==128 && lose_unlock && regmap[11]==0x5A) return HAL_ERROR;
    if (r==128 && final_check && late_status && ++final_check>2) {
        gpio.IDR=0xc000;
        if (late_status==1) return HAL_ERROR;
        *v=late_status==2 ? 0 : 128;
        return HAL_OK;
    }
    if (failures) { failures--; return HAL_ERROR; }
    if (r==0x08 && late_status) final_check=1;
    *v=regmap[r]; return HAL_OK;
}
static HAL_StatusTypeDef HAL_I2C_Mem_Write(int *p,int a,uint8_t r,int k,uint8_t *v,int n,int wait)
{
    if (latency(wait)!=HAL_OK) return HAL_TIMEOUT;
    if (r==1) power_writes++;
    if ((r==9 || r==11) && write_faults) { write_faults--; return HAL_ERROR; }
    if (r==1 && ignore_power) return HAL_OK;
    if (r==11) regmap[128]=*v ? 0 : 128;
    regmap[r]=*v; return HAL_OK;
}
#include "Stspin32G4.c"
#include "fun.h"
#define COMM_EN_USB 1
#define VOFA_LINK_UART 2
#define VOFA_GetLink() 1
#define CommUsb_Ready() 1
uint8_t g_reset_cause=RESET_CAUSE_BOR,g_reset_flags=4,g_reset_from_boot=1;
static uint8_t g_init_step=1, VOFA_DiagReq, VOFA_ReinitReq, VOFA_CalibResult, sampling;
#define Moto_SamplingReady() sampling
#define Moto_ControlledReinit() (sampling=1)
static char message[241];
static unsigned sent;
static int CommUsb_Tx(const uint8_t *bytes, uint16_t n) {
    assert(n < sizeof(message) && bytes[n-1]=='\n' && !memchr(bytes,0,n));
    memcpy(message,bytes,n); message[n]=0; sent++; return 1;
}
#include "heartbeat.inc"
static void heartbeat_test(void) {
    ms=0xfffffff0u;
    Stspin_ErrorStep=6;
    Stspin_Diag.detail_err=80;
    Stspin_Diag.elapsed_ms=400;
    Stspin_Diag.init_count=65535;
    Stspin_Diag.i2c_retries=Stspin_Diag.step_retries=255;
    App_HeartbeatAndRecoveryPoll();
    assert(!sent);
    ms+=100; App_HeartbeatAndRecoveryPoll();
    assert(sent==1 && strstr(message,"[4310-DIAG] rst=BOR(1,0x04,B) init=1 drv=6 sub=80"));
    assert(strstr(message,"rty=255/255 cnt=65535 ms=400\n"));
    ms+=100; App_HeartbeatAndRecoveryPoll();
    assert(sent==2 && !strcmp(message,"[4310-HB] sampling=0\n"));
    VOFA_DiagReq=1; App_HeartbeatAndRecoveryPoll();
    assert(!VOFA_DiagReq && sent==3 && strstr(message,"[4310-DIAG]"));
    VOFA_ReinitReq=1; App_HeartbeatAndRecoveryPoll();
    assert(!VOFA_ReinitReq && VOFA_CalibResult==1 && sent==4);
    ms+=2500; App_HeartbeatAndRecoveryPoll();
    assert(sent==4);
    puts("PASS diagnostic line, heartbeat isolation, wrap, explicit query and recovery");
}
int main(void) {
    heartbeat_test();
    ms=0xfffffff0u;
    BootProto_Init();
    ms+=14999;
    assert(BootProto_Run()==0);
    const uint8_t q[]={255,254,111,0,0,128,63};
    reject=5;
    for (int i=0;i<7;i++) BootProto_Feed(q[i]);
    assert(!strcmp(line,"\n@4310,1,255,0,5\n"));
    assert(!s_pending_erase && !s_active && !s_done);
    ms++;
    assert(BootProto_Run()==-1); /* even with no OTA start packet */
    BootProto_Init();
    s_active=1; s_fw_len=8; s_recv=8; s_fw_crc=crc=123;
    s_pending_finish=fail_commit=1;
    assert(!BootProto_Run() && !s_done && response==BOOT_NAK);
    fail_commit=0; s_pending_finish=1;
    assert(!BootProto_Run() && s_done && response==BOOT_ACK);
    gpio.IDR=0xc000u;
    ms=0xfffffff8u;
    failures=3;
    assert(Stspin_Init()==HAL_OK && !Stspin_ErrorStep && Stspin_Diag.i2c_retries==3);
#if STSPIN_CONFIG_VCC_12V
    assert(power_writes==1 && Stspin_Powmng==2);
    regmap[1]=0; ignore_power=1;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==3 && regmap[128]==128);
    ignore_power=0;
    lose_unlock=1;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==2 && regmap[128]==128);
    lose_unlock=0;
#else
    assert(!power_writes && !Stspin_Powmng);
    regmap[1]=1;
    assert(Stspin_Init()==HAL_OK && !power_writes && Stspin_Powmng==1);
#endif
    failures=100;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==1 && Stspin_Diag.elapsed_ms<=200);
    failures=0;
    gpio.IDR=0x4000u;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==7 && Stspin_Diag.detail_err==72);
    for (late_status=1;late_status<=3;late_status++) {
        gpio.IDR=0; final_check=0;
        if (late_status==3) assert(Stspin_Init()==HAL_OK);
        else {
            assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==6);
            assert(Stspin_Diag.detail_err==(late_status==1 ? 61 : 62));
        }
    }
    late_status=0;
    slow=49; write_faults=2; ms=0xfffffff0u;
    assert(Stspin_Init()==HAL_ERROR && Stspin_Diag.detail_err==80);
    assert(Stspin_Diag.elapsed_ms<=400 && Stspin_ErrorStep!=0);
    write_faults=slow=0;
    assert(Stspin_Init()==HAL_OK && Stspin_Diag.detail_err==0);
    puts("PASS boot, wrap, VCC policy, STATUS read failure, lock lost, nFAULT, timeout, recovery");
}
