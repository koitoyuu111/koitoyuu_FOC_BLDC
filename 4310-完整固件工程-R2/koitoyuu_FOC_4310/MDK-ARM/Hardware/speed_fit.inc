/* Encoder speed-only harmonics. Foreground, called from vofa_cmd.c.
 * Coefficients in degrees: Re(C2), Im(C2), Re(C8), Im(C8).
 * e(theta)=Re(C2*exp(j2theta)+C8*exp(j8theta)). */
#define FIT_MAGIC 0x33464954u
#define FIT_A 59u
#define FIT_B 60u
typedef struct {
    uint32_t magic,seq;
    float c[4];
    int32_t dir;
    uint32_t version,crc,seal;
} FitRecord;
typedef char FitRecordSize[(sizeof(FitRecord)==40u)?1:-1];
static float fit_ram[4],fit_stage[4];
static uint32_t fit_time,fit_tag,fit_seq;
static uint8_t fit_page,fit_error,fit_next;
static uint8_t Fit_Valid(const float *c)
{
    float a,b;
    unsigned i;
    for (i=0;i<4;i++) {
        uint32_t bits;
        memcpy(&bits,c+i,4);
        if ((bits&0x7f800000u)==0x7f800000u || fabsf(c[i])>0.6f) return 0;
    }
    a=sqrtf(c[0]*c[0]+c[1]*c[1]);
    b=sqrtf(c[2]*c[2]+c[3]*c[3]);
    return a<=0.6f && b<=0.15f && 2*a+8*b<=2.0f;
}

#ifdef TUNE_SIM
static FitRecord fit_sim[2];
static const FitRecord *Fit_Page(uint8_t p){return &fit_sim[p-FIT_A];}
static uint8_t Fit_Write(uint8_t p,const FitRecord *r) {
    memcpy(&fit_sim[p-FIT_A],r,tune_fail?16:sizeof(*r));
    return !tune_fail;
}
#else
static const FitRecord *Fit_Page(uint8_t p){
    return (const FitRecord *)(FLASH_BASE+(uint32_t)p*2048u);
}
static uint8_t Fit_Write(uint8_t p,const FitRecord *r){
    FLASH_EraseInitTypeDef e={0};
    uint32_t err=0,i=0;
    uint64_t w;
    if ((p!=FIT_A && p!=FIT_B) || HAL_FLASH_Unlock()!=HAL_OK) return 0;
    __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS);
    e.TypeErase=FLASH_TYPEERASE_PAGES;e.Banks=FLASH_BANK_1;e.Page=p;e.NbPages=1;
    if(HAL_FLASHEx_Erase(&e,&err)==HAL_OK){
        for(;i<sizeof(*r);i+=8){
            memcpy(&w,(const uint8_t*)r+i,8);
            if(HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD,(uint32_t)Fit_Page(p)+i,w)!=HAL_OK) break;
        }
    }
    HAL_FLASH_Lock();
    return i==sizeof(*r);
}
#endif

static uint8_t Fit_Check(const FitRecord *r){
    return r->magic==FIT_MAGIC && r->version==1 && r->seal==~r->seq &&
        (r->dir==1 || r->dir==-1) && r->crc==Tune_Crc(r,32) && Fit_Valid(r->c);
}
static void Fit_Apply(const float *c,int dir){
    uint32_t j;
    /* Disable ISR readers first. No interrupt masking during generation. */
    g_enc.fit_on=0;
    g_enc.fit_ready=0;
    g_enc.fit_count=0;
    g_enc.fit_delta=g_enc.fit_error=0;
    g_enc.fit_x1=g_enc.fit_x2=g_enc.fit_y1=g_enc.fit_y2=0;
    g_enc.fit_dir=(int8_t)dir;
    if(!c){memset(fit_ram,0,sizeof(fit_ram));return;}
    memcpy(fit_ram,c,sizeof(fit_ram));
    if(c[0]==0 && c[1]==0 && c[2]==0 && c[3]==0) return;
    for(j=0;j<256;j++){
        float t=(float)j*(_2PI/256.0f);
        float err=c[0]*cosf(2*t)-c[1]*sinf(2*t)+c[2]*cosf(8*t)-c[3]*sinf(8*t);
        float micro=err*17453.29252f;
        g_enc.fit_lut[j]=(int16_t)(micro+(micro>=0?0.5f:-0.5f));
    }
    g_enc.fit_lut[256]=g_enc.fit_lut[0];
    g_enc.fit_ready=1;
}
static void Fit_Load(void){
    uint8_t p;
    fit_seq=fit_page=fit_next=fit_error=0;
    for(p=FIT_A;p<=FIT_B;p++){
        const FitRecord *r=Fit_Page(p);
        if(Fit_Check(r) && (!fit_page || (int32_t)(r->seq-fit_seq)>0)){
            fit_page=p;fit_seq=r->seq;
        }
    }
    if(fit_page && Fit_Page(fit_page)->dir==M0_Param.enc_dir)
        Fit_Apply(Fit_Page(fit_page)->c,Fit_Page(fit_page)->dir);
    else Fit_Apply(NULL,0);
}
static uint8_t Fit_Match(void){
    return fit_page && Fit_Page(fit_page)->dir==M0_Param.enc_dir &&
        !memcmp(fit_ram,Fit_Page(fit_page)->c,sizeof(fit_ram));
}
static uint8_t Fit_Save(void){
    FitRecord r;
    uint8_t p=fit_page==FIT_A?FIT_B:FIT_A;
    if(Fit_Match()) return 1;
    r.magic=FIT_MAGIC;r.seq=fit_seq+1u;r.seal=~r.seq;r.version=1;
    r.dir=(int32_t)M0_Param.enc_dir;
    memcpy(r.c,fit_ram,sizeof(fit_ram));r.crc=Tune_Crc(&r,32);
    if(!Fit_Write(p,&r)||!Fit_Check(Fit_Page(p))||memcmp(&r,Fit_Page(p),sizeof(r)))return 0;
    fit_page=p;fit_seq=r.seq;return 1;
}
static uint32_t Fit_Tag(const float *c){return Tune_Crc(c,16)&TUNE_MASK;}
static void Fit_Status(uint32_t *w){
    w[3]=30300u;
    w[4]=(Tune_Stopped()?1u:0u)|(g_enc.fit_ready?2u:0u)|(g_enc.fit_on?4u:0u)|
         (fit_page?8u:0u)|(Fit_Match()?16u:0u)|(M0_Param.enc_dir<0?32u:0u)|
         (M0_Param.calib_ok?64u:0u)|(g_enc.fit_dir==M0_Param.enc_dir?128u:0u);
    if(M0_Param.sweep_tick)w[4]|=256u;
    if(M0_Param.sweep_stable>=5000u)w[4]|=512u;
    w[5]=fit_seq;w[6]=fit_error;
    memcpy(w+7,fit_ram,16);w[11]=Fit_Tag(fit_ram);
}
static void Fit_Command(uint8_t id,float v){
    uint8_t next=fit_next;
    uint32_t arg,now=HAL_GetTick();
    fit_next=tune_tx=0;fit_error=1;
    if(!Tune_Stopped() || !Moto_ConfirmStopped() || !Tune_Stopped())return;
    fit_error=2;
    if(now-fit_time>2000u)next=0;
    if(id>=0x79 && id<=0x7c){
        if(next!=id)return;
        fit_stage[id-0x79]=v;fit_next=id+1;fit_error=0;return;
    }
    if(!(v>=0 && v<=16777215.0f) || (float)(uint32_t)v!=v)return;
    arg=(uint32_t)v;
    if(id==0x7e && arg<=3){
        if(arg==0)g_enc.fit_on=0;
        if(arg==1){
            fit_error=3;
            if(!g_enc.fit_ready || !M0_Param.calib_ok || g_enc.fit_dir!=M0_Param.enc_dir)return;
            g_enc.fit_on=1;
        }
        if(arg==2)Fit_Load();
        if(arg==3)Fit_Apply(NULL,0);
        fit_error=0;return;
    }
    if(fabsf(M0_Param.enc_dir)!=1.0f || !M0_Param.calib_ok){fit_error=3;return;}
    if(id==0x78){fit_tag=arg;fit_time=now;fit_next=0x79;}
    else if(id==0x7d && next==id && arg==(fit_tag^0x3510au) && Fit_Tag(fit_stage)==fit_tag){
        if(!Fit_Valid(fit_stage)){fit_error=3;return;}
        Fit_Apply(fit_stage,(int)M0_Param.enc_dir);
    }
    else if(id==0x7e && arg==4){fit_time=now;fit_tag=Fit_Tag(fit_ram);fit_next=0x7f;}
    else if(id==0x7f && next==id && arg==(fit_tag^0x571abcu) && fit_tag==Fit_Tag(fit_ram)){
        if(g_enc.fit_ready && g_enc.fit_dir!=M0_Param.enc_dir){fit_error=3;return;}
        if(!Fit_Save()){fit_error=4;return;}
    } else return;
    fit_error=0;
}
