/*============================================================================
 * 文件    speed_fit.inc    编码器拟合、自检与齿槽参数
 *
 * 函数索引
 *   Fit_Valid()                        检查谐波系数的有效范围
 *   Fit_Page()                         按页号定位拟合记录
 *   Fit_Write()                        写入指定槽位并报告结果
 *   Fit_ReadSlot()                     校验槽位并解码兼容记录
 *   Fit_Apply()                        用系数建立机械角误差表
 *   Fit_Load()                         选择有效记录载入 RAM
 *   Fit_Match()                        比较已保存记录和当前系数与方向
 *   Fit_Save()                         保存拟合系数到备用页
 *   Fit_Tag()                          生成系数摘要
 *   Fit_Health()                       采集编码器健康计数快照
 *   Fit_TestStart()                    停机时记录自检起点
 *   Vofa_EncoderTestPoll()             轮询并记录自检终点
 *   Fit_TestReply()                    组装自检结果
 *   Fit_CogStatus()                    组装齿槽参数状态
 *   Fit_CogSet()                       解码补偿比例和延时
 *   Fit_Status()                       打包拟合状态与诊断量
 *   Fit_Command()                      分发拟合、开关及自检命令
 ============================================================================*/

/* 主循环计算有符号角误差（度），各阶贡献为复系数乘 exp(i·n·θ) 的实部。
 * 不参与换相。兼容旧记录，读取时不回写 Flash。 */
#define FIT_MAGIC 0x33464954u
#define FIT_A 59u
#define FIT_B 60u
#define FIT_COUNT 14u
static const uint8_t fit_order[7]={2,8,16,24,32,40,48};
typedef struct {
    uint32_t magic,seq;
    float c[4];
    int32_t dir;
    uint32_t version,crc,seal;
} FitLegacy;
typedef struct {
    uint32_t magic,seq;
    float c[FIT_COUNT];
    int32_t dir;
    uint32_t version,crc,seal;
} FitRecord;
typedef char FitRecordSize[(sizeof(FitRecord)==80u && sizeof(FitLegacy)==40u)?1:-1];
static float fit_ram[FIT_COUNT],fit_stage[FIT_COUNT];
static uint32_t fit_time,fit_tag,fit_seq;
static uint8_t fit_page,fit_error,fit_next;
/* 函数名  Fit_Valid()    功能  检查谐波系数的有效范围 */
static uint8_t Fit_Valid(const float *c)
{
    float total=0;
    unsigned i;
    for (i=0;i<FIT_COUNT;i++) {
        uint32_t bits;
        memcpy(&bits,c+i,4);
        if ((bits&0x7f800000u)==0x7f800000u || fabsf(c[i])>0.6f) return 0;
    }
    for (i=0;i<FIT_COUNT;i+=2){
        float slope=fit_order[i/2]*sqrtf(c[i]*c[i]+c[i+1]*c[i+1]);
        if(slope>1.2f)return 0;
        total+=slope;
    }
    return total<=2.0f;
}
#ifdef TUNE_SIM
static FitRecord fit_sim[2];
/* 函数名  Fit_Page()    功能  按页号定位拟合记录 */
static const FitRecord *Fit_Page(uint8_t p){return &fit_sim[p-FIT_A];}
/* 函数名  Fit_Write()    功能  写入指定槽位并报告结果 */
static uint8_t Fit_Write(uint8_t p,const FitRecord *r) {
    memcpy(&fit_sim[p-FIT_A],r,tune_fail?16:sizeof(*r));
    return !tune_fail;
}
#else
/* 函数名  Fit_Page()    功能  按页号定位拟合记录 */
static const FitRecord *Fit_Page(uint8_t p){
    return (const FitRecord *)(FLASH_BASE+(uint32_t)p*2048u);
}
/* 函数名  Fit_Write()    功能  写入指定槽位并报告结果 */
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

/* 函数名  Fit_ReadSlot()    功能  校验槽位并解码兼容记录 */
static uint8_t Fit_ReadSlot(uint8_t p,FitRecord *r){
    FitLegacy old;
    memcpy(r,Fit_Page(p),sizeof(*r));
    if(r->magic!=FIT_MAGIC)return 0;
    if(r->version==2 && r->seal==~r->seq && r->crc==Tune_Crc(r,72)){
        return (r->dir==1 || r->dir==-1) && Fit_Valid(r->c);
    }
    memcpy(&old,r,sizeof(old));
    if(old.version!=1 || old.seal!=~old.seq || old.crc!=Tune_Crc(&old,32) ||
       (old.dir!=1 && old.dir!=-1))return 0;
    memset(r->c,0,sizeof(r->c));
    memcpy(r->c,old.c,sizeof(old.c));
    r->dir=old.dir;
    return Fit_Valid(r->c);
}
/* 函数名  Fit_Apply()    功能  用系数建立机械角误差表 */
static void Fit_Apply(const float *c,int dir){
    uint32_t j,k;
    uint8_t any=0;
    g_enc.fit_on=0;
    g_enc.fit_ready=0;
    M0_Param.servo.fit=0;
    g_enc.fit_count=0;
    g_enc.fit_delta=g_enc.fit_error=0;
    g_enc.fit_x1=g_enc.fit_x2=g_enc.fit_y1=g_enc.fit_y2=0;
    g_enc.fit_dir=(int8_t)dir;
    if(!c){memset(fit_ram,0,sizeof(fit_ram));return;}
    memcpy(fit_ram,c,sizeof(fit_ram));
    for(k=0;k<FIT_COUNT;k++)if(c[k]!=0)any=1;
    if(!any)return;
    /* 暂停补偿读取后在主循环构建 1024 点表，中断不计算三角函数。 */
    for(j=0;j<ENC_FIT_N;j++){
        float t=(float)j*(_2PI/ENC_FIT_N);
        float err=0;
        for(k=0;k<7;k++)if(c[2*k]!=0 || c[2*k+1]!=0){
            float phase=t*fit_order[k];
            err+=c[2*k]*cosf(phase)-c[2*k+1]*sinf(phase);
        }
        float micro=err*17453.29252f;
        g_enc.fit_lut[j]=(int16_t)(micro+(micro>=0?0.5f:-0.5f));
    }
    g_enc.fit_lut[ENC_FIT_N]=g_enc.fit_lut[0];
    g_enc.fit_ready=1;
}
/* 函数名  Fit_Load()    功能  选择有效记录载入 RAM */
static void Fit_Load(void){
    uint8_t p;
    FitRecord r;
    fit_seq=fit_page=fit_next=fit_error=0;
    for(p=FIT_A;p<=FIT_B;p++){
        if(Fit_ReadSlot(p,&r) && (!fit_page || (int32_t)(r.seq-fit_seq)>0)){
            fit_page=p;fit_seq=r.seq;
        }
    }
    if(fit_page && Fit_ReadSlot(fit_page,&r) && r.dir==M0_Param.enc_dir)
        Fit_Apply(r.c,r.dir);
    else Fit_Apply(NULL,0);
}
/* 函数名  Fit_Match()    功能  比较已保存记录和当前系数与方向 */
static uint8_t Fit_Match(void){
    FitRecord r;
    return fit_page && Fit_ReadSlot(fit_page,&r) && r.dir==M0_Param.enc_dir &&
        !memcmp(fit_ram,r.c,sizeof(fit_ram));
}
/* 函数名  Fit_Save()    功能  保存拟合系数到备用页 */
static uint8_t Fit_Save(void){
    FitRecord r,check;
    uint8_t p=fit_page==FIT_A?FIT_B:FIT_A;
    if(Fit_Match()) return 1;
    r.magic=FIT_MAGIC;r.seq=fit_seq+1u;r.seal=~r.seq;r.version=2;
    r.dir=(int32_t)M0_Param.enc_dir;
    memcpy(r.c,fit_ram,sizeof(fit_ram));r.crc=Tune_Crc(&r,72);
    if(!Fit_Write(p,&r)||!Fit_ReadSlot(p,&check)||memcmp(&r,&check,sizeof(r)))return 0;
    fit_page=p;fit_seq=r.seq;return 1;
}
/* 函数名  Fit_Tag()    功能  生成系数摘要 */
static uint32_t Fit_Tag(const float *c){return Tune_Crc(c,sizeof(fit_ram))&TUNE_MASK;}
/* 自检快照只读，只有通过校验的 DMA 样本才增加有效采样计数。 */
/* 函数名  Fit_Health()    功能  采集编码器健康计数快照 */
static void Fit_Health(uint32_t *w){
    uint32_t mask=__get_PRIMASK();
    uint32_t stopped=Tune_Stopped();
    __disable_irq();
    w[3]=KOITOYUU_APP_VERSION;
    w[4]=stopped | (g_enc.en?2u:0u) | (Enc_IsHealthy()?4u:0u);
    w[5]=HAL_GetTick(); w[6]=g_enc.accepted; w[7]=g_enc.raw;
    w[8]=g_enc.timeout; w[9]=g_enc.glitch; w[10]=g_enc.losses; w[11]=g_enc.missed;
    __set_PRIMASK(mask);
}
/* 非阻塞采集自检，不改变 PWM、编码器配置、PI 或 Flash。
 * 用独立序号区分本次测试与旧快照。 */
static uint32_t enc_test_begin[13],enc_test_end[13],enc_test_token,enc_test_state;
/* 函数名  Fit_TestStart()    功能  停机时记录自检起点 */
static void Fit_TestStart(float v){
    if(!(v>=1 && v<=16777215.0f) || (float)(uint32_t)v!=v)return;
    if(!Tune_Stopped())return;
    enc_test_token=(uint32_t)v;
    Fit_Health(enc_test_begin);
    enc_test_state=1;
}
/* 函数名  Vofa_EncoderTestPoll()    功能  轮询并记录自检终点 */
void Vofa_EncoderTestPoll(void){
    if(enc_test_state!=1)return;
    uint32_t elapsed=HAL_GetTick()-enc_test_begin[5];
    if(elapsed<800u && Tune_Stopped())return;
    Fit_Health(enc_test_end);
    uint32_t ms=enc_test_end[5]-enc_test_begin[5];
    uint32_t n=enc_test_end[6]-enc_test_begin[6];
    uint8_t ok=ms>=800 && ms<=1200 && n>=19*ms && n<=21*ms &&
        (enc_test_begin[4]&enc_test_end[4]&7u)==7u &&
        enc_test_begin[7]<ENC_RES && enc_test_end[7]<ENC_RES &&
        !enc_test_begin[11] && !enc_test_end[11] &&
        enc_test_begin[8]==enc_test_end[8] && enc_test_begin[9]==enc_test_end[9] &&
        enc_test_begin[10]==enc_test_end[10];
    enc_test_state=ok?2u:3u;
}
/* 函数名  Fit_TestReply()    功能  组装自检结果 */
static void Fit_TestReply(uint32_t *w){
    const uint32_t *snap=w[2]==200u?enc_test_begin:enc_test_end;
    w[3]=enc_test_token;
    w[4]=snap[4] | (enc_test_state<<8);
    memcpy(w+5,snap+5,7*sizeof(uint32_t));
}
/* 函数名  Fit_CogStatus()    功能  组装齿槽参数状态 */
static void Fit_CogStatus(uint32_t *w){
    w[3]=KOITOYUU_APP_VERSION;
    w[4]=Tune_Stopped() | (Cog_IsValid()?2u:0u) | (M0_Param.cog_en?4u:0u);
    w[5]=M0_Param.cog_permille;
    w[6]=M0_Param.cog_delay_us;
    w[7]=(uint32_t)M0_Param.cog_friction_ua;
    w[8]=M0_Param.cog_friction_valid;
    w[11]=w[5]*1024u+w[6];
}
/* 函数名  Fit_CogSet()    功能  解码补偿比例和延时 */
static void Fit_CogSet(float v){
    uint32_t packed;
    tune_tx=fit_next=0;
    if(!Tune_Stopped() || !Moto_ConfirmStopped() || !Tune_Stopped())return;
    if(!(v>=0 && v<=1025000) || (float)(uint32_t)v!=v)return;
    packed=(uint32_t)v;
    if(packed/1024u>1000u || packed%1024u>1000u)return;
    M0_Param.cog_permille=packed/1024u;
    M0_Param.cog_delay_us=packed%1024u;
}
/* 函数名  Fit_Status()    功能  打包拟合状态与诊断量 */
static void Fit_Status(uint32_t *w){
    w[3]=KOITOYUU_APP_VERSION;
    w[4]=(Tune_Stopped()?1u:0u)|(g_enc.fit_ready?2u:0u)|(g_enc.fit_on?4u:0u)|
         (fit_page?8u:0u)|(Fit_Match()?16u:0u)|(M0_Param.enc_dir<0?32u:0u)|
         (M0_Param.calib_ok?64u:0u)|(g_enc.fit_dir==M0_Param.enc_dir?128u:0u);
    if(M0_Param.sweep_tick)w[4]|=256u;
    if(M0_Param.sweep_stable>=5000u)w[4]|=512u;
    w[5]=fit_seq;w[6]=fit_error;
    uint32_t pos=(w[2]-194u)*4u;
    if(pos<FIT_COUNT)memcpy(w+7,fit_ram+pos,pos==12?8:16);
    w[11]=Fit_Tag(fit_ram);
}
/* 函数名  Fit_Command()    功能  分发拟合、开关及自检命令 */
static void Fit_Command(uint8_t id,float v){
    uint8_t next=fit_next;
    uint32_t arg,now=HAL_GetTick();
    fit_next=tune_tx=0;fit_error=1;
    if(!Tune_Stopped() || !Moto_ConfirmStopped() || !Tune_Stopped())return;
    fit_error=2;
    if(now-fit_time>2000u)next=0;
    if(id>=0xb1 && id<=0xbe){
        if(next!=id)return;
        fit_stage[id-0xb1]=v;fit_next=id+1;fit_error=0;return;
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
    if(id==0xb0){fit_tag=arg;fit_time=now;fit_next=0xb1;}
    else if(id==0xbf && next==id && arg==(fit_tag^0x3510au) && Fit_Tag(fit_stage)==fit_tag){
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
