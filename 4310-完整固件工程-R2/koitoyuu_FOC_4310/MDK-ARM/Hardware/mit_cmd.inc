/*============================================================================
 * 文件    mit_cmd.inc    MIT 模式命令与状态快照，由 vofa_cmd.c 包含
 * 入口    Mit_Configure()、Mit_Arm()、Mit_Command()、Mit_Status()
 * 约定    仅使用 RAM，配置、使能、施加力矩是三个独立动作。
 *         主循环暂存 E0～E5，最后一帧通过全部检查后一次发布给 ADC 中断。
 ============================================================================*/

static struct
{
    float value[5];         /* rad、rad/s、N·m/rad、N·m·s/rad、N·m */
    uint32_t started_ms;    /* 首帧时间，按无符号差值处理回绕 */
    uint16_t tag;
    uint8_t next;           /* 下一个应收命令号，0 表示无事务 */
} s_mit_rx;

/* 函数名  Mit_NextTag()    功能  生成下一次操作的非零序号，零为上电未初始化值。 */
static uint16_t Mit_NextTag(uint16_t tag)
{
    return (tag == 65535u) ? 1u : (uint16_t)(tag + 1u);
}

/* 函数名  Mit_Ready()    功能  检查标定、零偏、编码器与电流限值，不代替模式和阶段检查。 */
static uint8_t Mit_Ready(void)
{
    return !s_estop && !Vofa_ProtoStopPending() && M0_Param.calib_ok &&
           Moto_CurrentOffsetReady() && Enc_IsHealthy() && !Calib_AutoBusy() &&
           !Cog_AutoBusy() && !M0_Param.smo_cal_on && !M0_Param.cog_cal &&
           isfinite(M0_Param.spd_iq_max) && M0_Param.spd_iq_max > 0.0f;
}

/***********************************************************
 * 函数名  Mit_Status()
 * @brief  组装 0x77 页 205，供上位机确认状态和实际接收的参数。
 * @param  w 为应答缓冲区。第 4 字按状态、组、模式、阶段分成四字节。
 * 输出    第 5～10 字为 Kt 及五个参数的浮点位模式，第 11 字为序号。
 ***********************************************************/
static void Mit_Status(uint32_t *w)
{
    MotoMitState *mit = &M0_Param.mit;
    float v[6];
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    w[3] = KOITOYUU_APP_VERSION;
    w[4] = (M0_Param.State == moto_Stop ? 1u : 0u) |
           (M0_Param.State == moto_Start ? 2u : 0u) | (Mit_Ready() ? 4u : 0u) |
           ((uint32_t)M0_Param.vofa_grp << 8) | ((uint32_t)M0_Param.Mode << 16) |
           ((uint32_t)mit->phase << 24);
    v[0] = mit->kt;
    v[1] = mit->target_rad;
    v[2] = mit->target_rad_s;
    v[3] = mit->kp;
    v[4] = mit->kd;
    v[5] = mit->ff_nm;
    w[11] = mit->tag ? mit->tag : 1u;
    __set_PRIMASK(mask);
    memcpy(&w[5], v, sizeof(v));
}

/***********************************************************
 * 函数名  Mit_Configure()
 * @brief  停机切入模式 10，清除上轮参数，仅保存本次试验的力矩常数。
 * @param  kt 为电机机械轴力矩常数，单位 N·m/A，与本机 Iq 定义一致。
 * @note   切模式不产生力矩，必须另发使能与完整目标事务。
 ***********************************************************/
static void Mit_Configure(float kt)
{
    MotoMitState *mit = &M0_Param.mit;
    if (!Tune_Stopped() || !Mit_Ready() || M0_Param.vofa_grp != VOFA_GRP_MIT ||
        !(kt >= 0.001f && kt <= 5.0f)) { return; }
    const uint16_t tag = Mit_NextTag(mit->tag ? mit->tag : 1u);
    Moto_Set_Mode(MIT_Mode);
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    *mit = (MotoMitState){0};
    mit->tag = tag;
    mit->kt = kt;
    mit->phase = MIT_CONFIGURED;
    __set_PRIMASK(mask);
}

/***********************************************************
 * 函数名  Mit_Arm()
 * @brief  仅在近静止且配置有效时以当前机械角为零，开始零电流等待。
 * @return 1 表示允许沿用统一使能流程，0 表示拒绝。
 ***********************************************************/
static uint8_t Mit_Arm(void)
{
    MotoMitState *mit = &M0_Param.mit;
    if (!Mit_Ready() || mit->phase != MIT_CONFIGURED ||
        M0_Param.vofa_grp != VOFA_GRP_MIT || M0_Param.cur_ang_src != CUR_ANG_ENC ||
        !(fabsf(g_enc.rpm) <= 5.0f)) { return 0u; }
    mit->origin_rad = Enc_MechRadDir(M0_Param.enc_dir);
    if (!isfinite(mit->origin_rad)) { return 0u; }
    mit->ticks_left = 15u * MOTO_CURRENT_HZ;
    mit->tag = Mit_NextTag(mit->tag);
    mit->phase = MIT_WAIT;
    return 1u;
}

/***********************************************************
 * 函数名  Mit_Command()
 * @brief  校验 0xE0～0xE6 的顺序、序号、时效与五项物理量范围。
 * @param  cmd 为命令号，value 为首尾序号或对应的浮点参数。
 * 输出    仅在使能后的等待阶段接受一次提交，旧包、乱序和超时均不产生输出。
 * @note   发布前关中断复核，避免在收包期间发生停机后又装载旧目标。
 ***********************************************************/
static void Mit_Command(uint8_t cmd, float value)
{
    static const float lower[5] = {-1.0f, -10.0f, 0.0f, 0.0f, -0.5f};
    static const float upper[5] = { 1.0f,  10.0f, 5.0f, 0.5f,  0.5f};
    MotoMitState *mit = &M0_Param.mit;
    const uint8_t expected = s_mit_rx.next;
    const uint32_t now = HAL_GetTick();
    s_mit_rx.next = 0u;
    if (M0_Param.Mode != MIT_Mode || M0_Param.State != moto_Start ||
        M0_Param.vofa_grp != VOFA_GRP_MIT || mit->phase != MIT_WAIT || !Mit_Ready()) { return; }
    if (cmd == CMD_MIT_BEGIN)
    {
        if (value != (float)mit->tag) { return; }
        s_mit_rx.started_ms = now;
        s_mit_rx.tag = mit->tag;
        s_mit_rx.next = cmd + 1u;
        return;
    }
    if (cmd != expected || now - s_mit_rx.started_ms > 100u ||
        s_mit_rx.tag != mit->tag) { return; }
    if (cmd < CMD_MIT_COMMIT)
    {
        const uint8_t i = cmd - CMD_MIT_BEGIN - 1u;
        if (value >= lower[i] && value <= upper[i])
        {
            s_mit_rx.value[i] = value;
            s_mit_rx.next = cmd + 1u;
        }
        return;
    }
    if (value != (float)mit->tag) { return; }
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    if (M0_Param.State == moto_Start && mit->phase == MIT_WAIT &&
        mit->ticks_left && Mit_Ready() && !Vofa_ProtoStopPending())
    {
        mit->target_rad = s_mit_rx.value[0];
        mit->target_rad_s = s_mit_rx.value[1];
        mit->kp = s_mit_rx.value[2];
        mit->kd = s_mit_rx.value[3];
        mit->ff_nm = s_mit_rx.value[4];
        mit->tag = Mit_NextTag(mit->tag);
        mit->ticks_left = MOTO_CURRENT_HZ / 2u;
        mit->phase = MIT_ACTIVE;
    }
    __set_PRIMASK(mask);
}
