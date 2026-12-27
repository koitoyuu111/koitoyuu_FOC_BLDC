/* 第 202 页回读位置参数。前馈、曲线和补偿位仅保存在 RAM。
 * 0x57 保留旧单位规则，绝对多圈和相对目标不能在停机时预装。 */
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
    uint32_t mask=__get_PRIMASK();
    __disable_irq();
    if (M0_Param.Mode==Position_Mode && M0_Param.State==moto_Start &&
        M0_Param.servo.phase && !M0_Param.servo.pending && !M0_Param.servo.auto_run &&
        !Vofa_ProtoStopPending() && Enc_IsHealthy() &&
        (M0_Param.vofa_grp==VOFA_GRP_SERVO || M0_Param.vofa_grp==VOFA_GRP_POS)) {
        float end = cmd==0xd4 ? v : M0_Param.servo.goal+v;
        if (fabsf(v)<=POS_LIMIT_DEG && fabsf(end)<=POS_LIMIT_DEG &&
            (cmd!=0xd6 || (M0_Param.vofa_grp==VOFA_GRP_SERVO &&
                M0_Param.servo.phase == POS_ARRIVED && fabsf(v)>=1 && fabsf(v)<=90))) {
            M0_Param.servo.request=v;
            /* 先发布参数，最后写入请求类型。中断只消费完整的一条。 */
            M0_Param.servo.pending = (cmd == 0xd4) ? POS_REQ_ABS_DEG :
                                     (cmd == 0xd5) ? POS_REQ_REL_DEG : POS_REQ_RETURN_DEG;
        }
    }
    __set_PRIMASK(mask);
}
