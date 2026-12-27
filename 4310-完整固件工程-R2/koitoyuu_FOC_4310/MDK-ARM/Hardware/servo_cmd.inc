/*============================================================================
 * 文件    servo_cmd.inc    位置伺服命令与诊断应答
 * 入口    Servo_Command()
 * 由 vofa_cmd.c 包含。串口命令由主循环解析，控制中断消费运动请求。
 *
 * 函数索引
 *   Servo_Command()                  处理 0xD0～0xD6 设置和运动请求
 *   Servo_Status()                   生成位置诊断页 202 的一致快照
 ============================================================================*/

/***********************************************************
 * 函数名  Servo_Status()
 * @brief  生成位置诊断页 202 的一致快照
 * @param  w 为应答缓冲区，至少容纳 12 个 uint32_t。
 * 输出    写入版本、状态、五个浮点字段、曲线和补偿位。
 * @note   临时屏蔽中断采集运行字段，恢复原中断屏蔽状态后复制浮点位模式。
 ***********************************************************/
static void Servo_Status(uint32_t *w)
{
    uint32_t mask = __get_PRIMASK();
    __disable_irq();
    w[3] = KOITOYUU_APP_VERSION;
    w[4] = (M0_Param.State==moto_Stop ? 1u:0u) |
           (M0_Param.Mode==Position_Mode ? 2u:0u) |
           (M0_Param.State==moto_Start ? 4u:0u) |
           (g_enc.fit_ready && g_enc.fit_dir==M0_Param.enc_dir ? 8u:0u) |
           (M0_Param.servo.auto_run ? 16u:0u) |
           ((uint32_t)M0_Param.vofa_grp<<8) | ((uint32_t)M0_Param.servo.phase<<16);
    float v[5] = {M0_Param.pos_kp,M0_Param.pos_vmax,M0_Param.pos_acc,
                  M0_Param.servo.ff,M0_Param.servo.goal};
    w[10] = M0_Param.servo.s_curve;
    w[11] = M0_Param.servo.fit;
    __set_PRIMASK(mask);
    memcpy(&w[5],v,sizeof(v));
}

/***********************************************************
 * 函数名  Servo_Command()
 * @brief  处理 0xD0～0xD6 设置和运动请求
 * @param  cmd 为命令号，v 为对应配置值或目标度数。
 * 输出    停机设置写入 RAM，运动请求先写数值再发布 pending。条件不符时忽略。
 * @note   运动须处于位置模式且编码器健康。往返还要求组 11 和已到位状态。
 ***********************************************************/
static void Servo_Command(uint8_t cmd, float v)
{
    if (cmd <= 0xd3) {
        if (!Tune_Stopped()) return;
        switch (cmd) {
        case 0xd0: if (v>=10 && v<=3000) M0_Param.pos_acc=v; break;
        case 0xd1: if (v>=0 && v<=1) M0_Param.servo.ff=v; break;
        case 0xd2: if (v==0 || v==1) M0_Param.servo.s_curve=(uint8_t)v; break;
        case 0xd3:
            if (v==0 || (v>=1 && v<=3 && (int)v==v &&
                g_enc.fit_ready && g_enc.fit_dir==M0_Param.enc_dir)) M0_Param.servo.fit=(uint8_t)v;
            break;
        }
        return;
    }
    /* 0xD9 一次提交两档对照，避免断线后留下待生效的附加参数。
     * 数值为 0x360000 + (有符号整度偏移 + 90) × 1024 + 前馈千分数。 */
    float test_ff = 0.0f;
    if (cmd == 0xd9) {
        if (!(v >= 0x360000 && v < 0x360000 + 181*1024) || v != (uint32_t)v) return;
        uint32_t data = (uint32_t)v - 0x360000u;
        if ((data & 1023u) > 1000u) return;
        test_ff = (float)(data & 1023u) / 1000.0f;
        v = (float)(data >> 10) - 90.0f;
    }
    uint32_t mask=__get_PRIMASK();
    __disable_irq();
    if (M0_Param.Mode==Position_Mode && M0_Param.State==moto_Start &&
        M0_Param.servo.phase && !M0_Param.servo.pending && !M0_Param.servo.auto_run &&
        !Vofa_ProtoStopPending() && Enc_IsHealthy() &&
        (M0_Param.vofa_grp==VOFA_GRP_SERVO || M0_Param.vofa_grp==VOFA_GRP_POS)) {
        float end = cmd==0xd4 ? v : M0_Param.servo.goal+v;
        if (fabsf(v)<=POS_LIMIT_DEG && fabsf(end)<=POS_LIMIT_DEG &&
            ((cmd!=0xd6 && cmd!=0xd9) || (M0_Param.vofa_grp==VOFA_GRP_SERVO &&
                M0_Param.servo.phase == POS_ARRIVED && fabsf(v)>=1 && fabsf(v)<=90))) {
            M0_Param.servo.request=v;
            M0_Param.servo.test_ff=test_ff;
            /* 先发布参数，最后写入请求类型。中断只消费完整的一条。 */
            M0_Param.servo.pending = (cmd == 0xd4) ? POS_REQ_ABS_DEG :
                                     (cmd == 0xd5) ? POS_REQ_REL_DEG :
                                     (cmd == 0xd9) ? POS_REQ_FF_PAIR : POS_REQ_RETURN_DEG;
        }
    }
    __set_PRIMASK(mask);
}
