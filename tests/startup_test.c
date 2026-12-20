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

typedef enum {HAL_OK, HAL_ERROR} HAL_StatusTypeDef;
static struct { uint32_t IDR; } gpio;
#define GPIOE (&gpio)
#define GPIO_PIN_14 0x4000
#define GPIO_PIN_15 0x8000
#define I2C_MEMADD_SIZE_8BIT 1
#define __HAL_I2C_ENABLE(x) ((void)0)
static int hi2c3, failures, ignore_power;
static uint8_t regmap[256];
static void HAL_Delay(uint32_t n) { ms+=n; }
static HAL_StatusTypeDef HAL_I2C_Mem_Read(int *p,int a,uint8_t r,int k,uint8_t *v,int n,int wait)
{
    if (failures) { failures--; return HAL_ERROR; }
    *v=regmap[r]; return HAL_OK;
}
static HAL_StatusTypeDef HAL_I2C_Mem_Write(int *p,int a,uint8_t r,int k,uint8_t *v,int n,int wait)
{
    if (r==1 && ignore_power) return HAL_OK;
    if (r==11) regmap[128]=*v ? 0 : 128;
    regmap[r]=*v; return HAL_OK;
}
#include "Stspin32G4.c"
int main(void) {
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
    failures=2;
    assert(Stspin_Init()==HAL_OK && Stspin_Powmng==2 && !Stspin_ErrorStep);
    failures=3;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==1);
    regmap[1]=0; ignore_power=1;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==3 && regmap[128]==128);
    ignore_power=0; gpio.IDR=0x4000u;
    assert(Stspin_Init()==HAL_ERROR && Stspin_ErrorStep==7);
    puts("PASS boot wait timeout, wrap, query, commit failure, driver retry, VCC readback, nFAULT");
}
