/* 补偿配置独立事务。调参与补偿共用双页，提交时只替换选中的分区。 */
static CompConfig comp_stage;
static uint32_t comp_base, comp_time;
static uint8_t comp_next, comp_code;

/* 函数名 Comp_Valid()  功能 检查位域、比例、延迟及有限数。 */
static uint8_t Comp_Valid(const CompConfig *c)
{
    return c->switches <= 15u && c->ff >= 0 && c->ff <= 1 &&
           c->permille <= 1000u && c->delay_us <= 1000u;
}

/* 函数名 Comp_Tag()  功能 将四个配置字的 CRC 缩至浮点可精确传输的整数。 */
static uint32_t Comp_Tag(const CompConfig *c)
{
    return Tune_Crc(c,sizeof(*c)) & TUNE_MASK;
}

/* 函数名 Comp_Current()  功能 读取真实运行配置，不包含试验临时覆盖。 */
static CompConfig Comp_Current(void)
{
    CompConfig c;
    c.switches = M0_Param.cog_en | (g_enc.fit_on<<1) | (M0_Param.servo.fit<<2);
    c.ff = M0_Param.servo.ff;
    c.permille = M0_Param.cog_permille;
    c.delay_us = M0_Param.cog_delay_us;
    return c;
}

/* 函数名 Comp_Apply()  功能 停机期间或启动加载期一次更新全部配置。 */
static void Comp_Apply(CompConfig c)
{
    M0_Param.cog_en = c.switches & 1u;
    g_enc.fit_on = (c.switches>>1) & 1u;
    M0_Param.servo.fit = c.switches>>2;
    M0_Param.servo.ff = c.ff;
    M0_Param.cog_permille = c.permille;
    M0_Param.cog_delay_us = c.delay_us;
}

/* 函数名 Comp_Calibrated()  功能 拒绝异常零点和未确定的编码器方向。 */
static uint8_t Comp_Calibrated(void)
{
    return M0_Param.calib_ok && isfinite(M0_Param.theta_off) && fabsf(M0_Param.enc_dir)==1.0f;
}

/* 函数名 Comp_Stored()  功能 检查零点、方向和齿槽表是否已独立保存。 */
static uint8_t Comp_Stored(void)
{
#ifdef TUNE_SIM
    return Comp_Calibrated() ? (Cog_IsValid()?3u:1u) : 0u;
#else
    const Calib_Data *p = (const Calib_Data*)CALIB_FLASH_ADDR;
    if (!Comp_Calibrated() || !Calib_IsValid() ||
        p->theta_off != M0_Param.theta_off || p->enc_dir != M0_Param.enc_dir) return 0;
    return Cog_IsValid() && !memcmp(&g_cog,(const void*)(CALIB_FLASH_ADDR+COG_FLASH_OFFSET),sizeof(g_cog)) ? 3u:1u;
#endif
}

/* 函数名 Comp_Record()  功能 仅绑定当前开启项依赖的数据，换表后禁止隐式重启补偿。 */
static CompRecord Comp_Record(CompConfig c)
{
    const float cal[2]={M0_Param.enc_dir,M0_Param.theta_off};
    CompRecord r={0};
    r.cfg=c;
    if (c.switches) r.calib_crc=Tune_Crc(cal,sizeof(cal));
    if (c.switches&1u) r.cog_crc=Tune_Crc(&g_cog,sizeof(g_cog));
    if (c.switches&14u) r.fit_crc=Tune_Crc(fit_ram,sizeof(fit_ram));
    return r;
}

/* 函数名 Comp_FitReady()  功能 检查编码器拟合方向是否匹配。 */
static uint8_t Comp_FitReady(void)
{
    return g_enc.fit_ready && g_enc.fit_dir==M0_Param.enc_dir;
}

/* 函数名 Comp_Restore()  功能 旧页保持开关关闭，新页逐项核验标定后恢复。 */
static void Comp_Restore(const CompRecord *saved)
{
    CompConfig c=Comp_Current();
    c.switches=0;
    comp_next=comp_code=0;
    if (saved) {
        CompRecord live=Comp_Record(saved->cfg);
        c=saved->cfg;
        if (!Comp_Calibrated() || live.calib_crc!=saved->calib_crc) c.switches=0;
        if (!Cog_IsValid() || live.cog_crc!=saved->cog_crc) c.switches&=~1u;
        if (!Comp_FitReady() || live.fit_crc!=saved->fit_crc) c.switches&=~14u;
    }
    Comp_Apply(c);
}

/* 函数名 Comp_Status()  功能 页 203 分别报告运行值、依赖状态、事务结果与保存摘要。 */
static void Comp_Status(uint32_t *w)
{
    CompRecord r=Comp_Record(Comp_Current());
    const CompRecord *saved=(Tune_Sections()&RECORD_COMP)?&Tune_Page(tune_slot)->comp:NULL;
    if (comp_next && HAL_GetTick()-comp_time>3000u) {comp_next=0;comp_code=2;}
    w[3]=KOITOYUU_APP_VERSION;
    w[4]=Tune_Stopped() | (saved?2u:0u) | (saved && !memcmp(saved,&r,sizeof(r))?4u:0u) |
        (Cog_IsValid()?8u:0u) | (Comp_FitReady()?16u:0u) | (Comp_Calibrated()?32u:0u) |
        (Fit_Match()?64u:0u) | (Comp_Stored()==3?128u:0u) | ((uint32_t)comp_code<<8) |
        ((comp_next==0xc9?2u:comp_next?1u:0u)<<16);
    w[5]=tune_seq;
    memcpy(w+6,&r.cfg,sizeof(r.cfg));
    w[10]=Comp_Tag(&r.cfg);
    w[11]=saved?Comp_Tag(&saved->cfg):0u;
}

/* 函数名 Comp_Command()  功能 C2～C7 暂存和提交 RAM，C8/C9 仅保存已核对的运行值。 */
static void Comp_Command(uint8_t id,float v)
{
    uint32_t now=HAL_GetTick();
    CompConfig cur=Comp_Current();
    uint8_t next=comp_next;
    comp_next=tune_tx=fit_next=0;
    comp_code=1;
    if (!Tune_Stopped()) return;
    comp_code=3;
    if (!(v>=0 && v<=16777215.0f) || (id!=0xc4 && (float)(uint32_t)v!=v)) return;
    comp_code=2;
    if (id==0xc2 || id==0xc8) {
        comp_base=Comp_Tag(&cur);
        if ((uint32_t)v!=comp_base) return;
        comp_stage=cur;
        comp_time=now;
    } else {
        if (id!=next || now-comp_time>3000u || Comp_Tag(&cur)!=comp_base) return;
        switch(id) {
        case 0xc3: comp_stage.switches=(uint32_t)v; break;
        case 0xc4: comp_stage.ff=v; break;
        case 0xc5: comp_stage.permille=(uint32_t)v; break;
        case 0xc6: comp_stage.delay_us=(uint32_t)v; break;
        default: {
            uint32_t bits=comp_stage.switches;
            if ((uint32_t)v!=(Comp_Tag(&comp_stage)^(id==0xc7?0x361001u:0x361002u))) return;
            comp_code=3;
            if (!Comp_Valid(&comp_stage)) return;
            comp_code=1;
            if (!Moto_ConfirmStopped() || !Tune_Stopped()) return;
            comp_code=5;
            if ((bits && !Comp_Calibrated()) || ((bits&1u) && !Cog_IsValid()) ||
                ((bits&14u) && !Comp_FitReady())) return;
            if (id==0xc7) Comp_Apply(comp_stage);
            else {
                CompRecord rec=Comp_Record(cur);
                if ((bits&14u) && !Fit_Match()) {comp_code=6;return;}
                if (bits && Comp_Stored()<((bits&1u)?3u:1u)) {comp_code=7;return;}
                if (!Tune_Save(NULL,&rec)) {comp_code=4;return;}
            }
            comp_code=0;
            return;
        }}
    }
    comp_code=0;
    comp_next=id+1u;
}
