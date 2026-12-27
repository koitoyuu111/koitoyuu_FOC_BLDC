/* 4310 App 3.4.0. Included by vofa_cmd.c, foreground only. No target, mode,
 * enable command or calibration record belongs to the tuning flash bank. */
#include <string.h>
#define TUNE_VERSION 30100u
#define TUNE_N 31u
#define TUNE_TOTAL 45u
#define TUNE_MAGIC 0x334B544Bu
#define TUNE_PAGE0 61u
#define TUNE_PAGE1 62u
#define TUNE_MASK 0xffffffu

typedef struct {
    uint32_t magic, version, seq;
    float values[TUNE_N];
    uint32_t crc, seal;
} TuneRecord;
typedef char TuneSizeCheck[(sizeof(TuneRecord)==144u)?1:-1];

static float tune_lpf, tune_flux, tune_kt, tune_cur_fre, tune_view[TUNE_TOTAL], tune_stage[TUNE_N];
/* v3.0 stored 29 floats, with CRC and seal eight bytes earlier. */
typedef struct {
    uint32_t magic, version, seq;
    float values[29];
    uint32_t crc, seal;
} TuneRecord30;
typedef char TuneSizeCheck30[(sizeof(TuneRecord30)==136u)?1:-1];

static uint8_t tune_tx, tune_code, tune_slot, tune_legacy;
static uint32_t tune_time, tune_seq, tune_base, tune_snapshot;
static uint8_t tune_flags;

static uint32_t Tune_Crc(const void *ptr, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)ptr;
    uint32_t crc = 0xffffffffu, i;
    while (n--) {
        crc ^= *p++;
        for (i=0; i<8; ++i) crc=(crc>>1)^((crc&1u)?0xedb88320u:0u);
    }
    return ~crc;
}

static uint32_t Tune_Tag(const float *v)
{
    return Tune_Crc(v, TUNE_N * sizeof(float)) & TUNE_MASK;
}

static void Tune_Read(float *v)
{
    tune_lpf = Enc_GetLpfFc();
    tune_flux = M_4310_Flux;
    tune_kt = M_4310_Kt_pk;
    tune_cur_fre = Cur_Loop_Fre;
    if ((M0_Param.cur_bw < CUR_BW_MIN_HZ) && (M0_Param.Ls > 1.0e-5f)) {
        M0_Param.cur_bw = _myClamp(M0_Param.cur_kp / (_2PI * M0_Param.Ls),
                                   CUR_BW_MIN_HZ, CUR_BW_MAX_HZ);
    }
#define RW(i,key,lo,hi,flag) v[i] = (float)(key);
#define RO(i,key) v[i] = (float)(key);
#include "tune.def"
#undef RW
#undef RO
}

static uint8_t Tune_Valid(const float *v)
{
    uint32_t i,bits;
    for (i=0;i<TUNE_N;i++) {
        memcpy(&bits,&v[i],4);
        if ((bits & 0x7f800000u)==0x7f800000u) return 0;
    }
#define RW(i,key,lo,hi,flag) if (v[i]<(float)(lo) || v[i]>(float)(hi) || ((flag) && v[i]!=0 && v[i]!=1)) return 0;
#define RO(i,key)
#include "tune.def"
#undef RW
#undef RO
    return 1;
}

static void Tune_Apply(const float *v)
{
    /* Called before PWM start or after confirmed stop. */
#define RW(i,key,lo,hi,flag) key = v[i];
#define RO(i,key)
#include "tune.def"
#undef RW
#undef RO
    Enc_SetLpfFc(tune_lpf);
    SMO_SetParams(M0_Param.Rs, M0_Param.Ls);
    Moto_Current_ClearInteg();
    M0_Param.spd_integ=0.0f;
}

#ifndef TUNE_SIM
static const TuneRecord *Tune_Page(uint8_t page)
{
    return (const TuneRecord *)(FLASH_BASE + (uint32_t)page * 2048u);
}
static uint8_t Tune_Write(uint8_t page,const TuneRecord *rec)
{
    FLASH_EraseInitTypeDef erase={0};
    uint32_t err=0, i;
    uint64_t word;
    uint8_t ok=0;
    if (page!=TUNE_PAGE0 && page!=TUNE_PAGE1) return 0;
    if (HAL_FLASH_Unlock()!=HAL_OK) return 0;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    erase.TypeErase=FLASH_TYPEERASE_PAGES;
    erase.Banks=FLASH_BANK_1;
    erase.Page=page;
    erase.NbPages=1;
    if (HAL_FLASHEx_Erase(&erase,&err)==HAL_OK) {
        for (i=0; i<sizeof(*rec); i+=8) {
            memcpy(&word,(const uint8_t*)rec+i,8);
            if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,(uint32_t)Tune_Page(page)+i,word)!=HAL_OK) break;
        }
        ok=(i==sizeof(*rec));
    }
    HAL_FLASH_Lock();
    return ok;
}
#else
static TuneRecord tune_sim[2];
static uint8_t tune_fail;
static const TuneRecord *Tune_Page(uint8_t page) { return &tune_sim[page-TUNE_PAGE0]; }
static uint8_t Tune_Write(uint8_t page,const TuneRecord *rec)
{
    memcpy(&tune_sim[page-TUNE_PAGE0],rec,tune_fail?32:sizeof(*rec));
    return !tune_fail;
}
#endif

static uint8_t Tune_Check(const TuneRecord *r)
{
    return r->magic==TUNE_MAGIC && r->version==TUNE_VERSION &&
        r->seal==~r->seq && r->crc==Tune_Crc(r,sizeof(*r)-8) && Tune_Valid(r->values);
}
/* Decode to RAM only. Never erase a valid old page during boot. */
static uint8_t Tune_Decode(const TuneRecord *page, float *values)
{
    TuneRecord30 old;
    if (Tune_Check(page)) {
        memcpy(values,page->values,sizeof(tune_stage));
        return 1;
    }
    if (page->version!=30000u) return 0;
    memcpy(&old,page,sizeof(old));
    if (old.magic!=TUNE_MAGIC || old.seal!=~old.seq ||
        old.crc!=Tune_Crc(&old,sizeof(old)-8)) return 0;
    memcpy(values,old.values,sizeof(old.values));
    /* Old current limit was 0.8 A. Validate before using Ls as a divisor. */
    values[29]=CUR_BW_DEF_HZ;
    values[30]=1.0f; /* legacy speed PI used the full proportional setpoint */
    if (!Tune_Valid(values) || values[4]>0.8f) return 0;
    values[29]=_myClamp(values[0]/(_2PI*values[28]),CUR_BW_MIN_HZ,CUR_BW_MAX_HZ);
    return 1;
}

static void Fit_Load(void);
void Tune_Load(void)
{
    uint8_t page;
    float candidate[TUNE_N];
    tune_tx=0;
    tune_slot=0;
    tune_seq=0;
    tune_legacy=0;
    for (page=TUNE_PAGE0;page<=TUNE_PAGE1;++page) {
        const TuneRecord *r=Tune_Page(page);
        if (tune_slot && (int32_t)(r->seq-tune_seq)<=0) continue;
        if (!Tune_Decode(r,candidate)) continue;
        memcpy(tune_stage,candidate,sizeof(candidate));
        tune_slot=page;
        tune_seq=r->seq;
        tune_legacy=(uint8_t)(r->version!=TUNE_VERSION);
    }
    if (tune_slot) Tune_Apply(tune_stage);
    Fit_Load();
}

static uint8_t Tune_Save(const float *v)
{
    TuneRecord rec;
    uint8_t dest=tune_slot==TUNE_PAGE0 ? TUNE_PAGE1 : TUNE_PAGE0;
    if (tune_slot && !tune_legacy && memcmp(Tune_Page(tune_slot)->values,v,sizeof(rec.values))==0) return 1;
    rec.magic=TUNE_MAGIC;
    rec.version=TUNE_VERSION;
    rec.seq=tune_seq+1u;
    rec.seal=~rec.seq;
    memcpy(rec.values,v,sizeof(rec.values));
    rec.crc=Tune_Crc(&rec,sizeof(rec)-8);
    if (!Tune_Write(dest,&rec) || memcmp(Tune_Page(dest),&rec,sizeof(rec))!=0 || !Tune_Check(Tune_Page(dest))) return 0;
    tune_seq=rec.seq;
    tune_slot=dest;
    tune_legacy=0;
    return 1;
}

static uint8_t Tune_Stopped(void)
{
    return !s_estop && M0_Param.State==moto_Stop && !Calib_AutoBusy() && !Cog_AutoBusy() &&
        !M0_Param.smo_cal_on && !Vofa_ProtoStopPending();
}

static void Reply_Words(uint32_t *f)
{
    uint32_t i;
    uint8_t msg[152]="\n@4310,", n=7;
    f[12]=Tune_Crc(f,48);
    for(i=0;i<13;i++) {
        uint32_t div=1000000000u;
        if(i) msg[n++]=',';
        while(div>1 && div>f[i]) div/=10;
        for(;div;div/=10) {msg[n++]=(uint8_t)('0'+f[i]/div); f[i]%=div;}
    }
    msg[n++]='\n';
    (void)CommUsb_Tx(msg,n);
}

/* 0x70 requests a page of five IEEE-754 words. Page zero latches a snapshot.
 * 127 is a staging barrier. Status and parameter responses use separate types. */
static void Tune_Reply(uint32_t request)
{
    uint32_t f[13]={0}, i, pos=(request&127u)*5u;
    if (!(request>>7)) return;
    if (!pos) {
        tune_snapshot=request>>7;
        Tune_Read(tune_view);
        tune_flags=(Tune_Stopped()?1u:0u)|(tune_slot?2u:0u)|
            (tune_legacy?8u:0u)|
            ((tune_slot && !tune_legacy && !memcmp(tune_view,Tune_Page(tune_slot)->values,sizeof(tune_stage)))?4u:0u);
    } else if (pos!=635u && ((request>>7)!=tune_snapshot || pos>=TUNE_TOTAL)) return;
    f[0]=request>>7;
    f[1]=254;
    f[2]=request&127u;
    f[3]=30500u;  /* App version. Flash layout stays 30100. */
    f[4]=tune_flags | ((uint32_t)tune_code<<8) | ((uint32_t)tune_tx<<16);
    f[5]=tune_seq;
    f[6]=TUNE_TOTAL;
    for (i=0;i<5 && pos+i<TUNE_TOTAL;i++) memcpy(&f[7+i],&tune_view[pos+i],4);
    Reply_Words(f);
}

static uint8_t Tune_Dispatch(uint8_t id,float val)
{
    uint32_t arg=0, now=HAL_GetTick();
    float current[TUNE_TOTAL];
    uint8_t tx=tune_tx;
    if (tx && now-tune_time>3000u) { tune_tx=tx=0; tune_code=2; }
    if (id<0x70 || (id>0x74 && (id<0x80 || id>=0x80+TUNE_N))) {
        if (id!=CMD_HW_QUERY && id!=CMD_STATUS_QUERY && id!=CMD_DIAG_QUERY) tune_tx=0;
        return 0;
    }
    if (id>=0x80) {
        if (tx==1) tune_stage[id-0x80]=val;
        return 1;
    }
    if (!(val>=0 && val<=16777215.0f) || (float)(uint32_t)val!=val) {tune_tx=0;return 1;}
    arg=(uint32_t)val;
    if (id==0x70) {Tune_Reply(arg);return 1;}
    tune_tx=0;
    tune_code=1;
    if (!Tune_Stopped()) return 1;
    Tune_Read(current);
    tune_code=2;
    if (id==0x71 || id==0x73) {
        if (arg!=Tune_Tag(current)) return 1;
        tune_tx=id==0x71 ? 1u:2u;
        tune_time=now;
        tune_base=Tune_Tag(current);
        memcpy(tune_stage,current,sizeof(tune_stage));
        tune_code=0;
        return 1;
    }
    if (!tx || tune_base!=Tune_Tag(current) || (tx==1 && id!=0x72) || (tx==2 && id!=0x74)) return 1;
    if (arg!=(Tune_Tag(tune_stage)^(tx==2?0x4310a5u:0u))) return 1;
    tune_code=3;
    /* Slots 25 and 26 retain their wire positions but no longer drive the PI. */
    if (!Tune_Valid(tune_stage) || tune_stage[25]!=current[25] ||
        tune_stage[26]!=current[26]) return 1;
    tune_code=1;
    if (!Moto_ConfirmStopped() || !Tune_Stopped()) return 1;
    if (tx==1) Tune_Apply(tune_stage);
    else if (!Tune_Save(tune_stage)) {tune_code=4;return 1;}
    tune_code=0;
    return 1;
}
