/* 函数名 Bench_Ready()  功能 只允许已使能、反馈健康、无停机请求的有感模式。 */
static uint32_t Bench_Ready(void)
{
    uint32_t ready=0;
    const float rpm=g_enc.rpm*M0_Param.enc_dir;
    if (s_estop || M0_Param.State!=moto_Start || !Enc_IsHealthy() || !M0_Param.calib_ok ||
        Vofa_ProtoStopPending() || M0_Param.cur_ang_src!=CUR_ANG_ENC || M0_Param.cog_cal) return 0;
    if (M0_Param.Mode==Current_Mode && M0_Param.vofa_grp==VOFA_GRP_CUR &&
        !M0_Param.cog_en && !M0_Param.Id_tgt && !M0_Param.Iq_tgt &&
        fabsf(rpm)<5 && fabsf(M0_Param.Id)<0.1f && fabsf(M0_Param.Iq)<0.1f) ready|=1u;
    if (M0_Param.Mode==Speed_Mode && M0_Param.spd_en && !M0_Param.ang_on &&
        fabsf(M0_Param.spd_target_rpm)>=60 && fabsf(M0_Param.spd_target_rpm)<=800 &&
        fabsf(M0_Param.spd_target_rpm-rpm)<30) {
        if (M0_Param.vofa_grp==VOFA_GRP_COMPARE && Cog_IsValid() &&
            !M0_Param.cog_en && M0_Param.cog_permille) ready|=2u;
        if (M0_Param.vofa_grp==VOFA_GRP_ENCFIT && Comp_FitReady()) ready|=4u;
    }
    return ready;
}

/* 函数名 Bench_Status()  功能 页 204 报告试验许可、剩余时间、模式与原始目标。 */
static void Bench_Status(uint32_t *w)
{
    w[3]=KOITOYUU_APP_VERSION;
    w[4]=Bench_Ready();
    w[5]=M0_Param.cog_test_ticks;
    w[6]=M0_Param.vofa_grp;
    float rpm=M0_Param.spd_target_rpm;
    memcpy(w+7,&rpm,4);
    w[8]=M0_Param.sweep_tick;
    w[9]=M0_Param.State==moto_Start;
    w[10]=M0_Param.servo.auto_run;
    w[11]=M0_Param.servo.phase;
}

/* 函数名 Bench_Command()  功能 D7 单次 Id 捕获，D8 齿槽关开各四秒。均不改变使能与运动目标。 */
static void Bench_Command(uint8_t cmd,float value)
{
    uint32_t mask=__get_PRIMASK();
    __disable_irq();
    if (cmd==0xd7 && value==13825 && (Bench_Ready()&1u)) Trace_PulseBegin();
    if (cmd==0xd8 && value==13826 && (Bench_Ready()&2u) && !M0_Param.cog_test_ticks) {
        M0_Param.cog_test_rpm=M0_Param.spd_target_rpm;
        M0_Param.cog_test_ticks=BENCH_COG_HALF*2u;
    }
    __set_PRIMASK(mask);
}
