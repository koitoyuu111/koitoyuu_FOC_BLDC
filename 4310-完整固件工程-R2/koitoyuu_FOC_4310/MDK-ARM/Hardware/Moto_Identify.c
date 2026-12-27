/*============================================================================
 * 文件    Moto_Identify.c    相电阻、相电感与编码器对齐
 * 入口    Moto_Identify_Step()
 * 由 0x5D 启动。辨识运行时施加电压，参数在各阶段更新到 RAM。
 * 成功不自动写入 Flash。失败或中止不能推断此前阶段的参数已回滚。
 *
 * 函数索引
 *   Moto_Identify_Start()            进入辨识模式并初始化工作点和计数器
 *   Moto_Identify_Step()             推进电阻、电感、编码器对齐及结束阶段
 *   idn_fail()                       结束异常辨识并撤销输出
 *   Moto_Identify_Abort()            由外部请求取消辨识
 *   Moto_Identify_TakeSaveFlag()     读取并清除辨识保存请求
 ============================================================================*/

#include "Moto_Identify.h"
#include "Moto.h"
#include "Moto_Task.h"
#include "vofa.h"
#include "Calib.h"
#include "SMO.h"        /*辨识完要同步观测器模型参数（SMO_SetParams） */
#include <math.h>

/* 电阻、电感和对齐阶段共用注入电压与采样通路。 */

typedef enum
{
    IDN_RES = 0,     /* 电阻辨识 */
    IDN_IND,         /* 电感辨识 */
    IDN_ENC,         /* 编码器对齐 */
    IDN_DONE,
    IDN_FAIL
} IDN_ST;

static IDN_ST   st      = IDN_RES;
static uint8_t  flag    = 0u;
static uint8_t  cflag   = 0u;
static uint32_t waitTim = 0u;
static uint32_t total   = 0u;
static float    ud      = 0.0f, uq = 0.0f;
static float    vset[2] = {0.0f, 0.0f};    /* 两个工作点电压 */
static float    cavg[2] = {0.0f, 0.0f};    /* 两个工作点电流平均 */
static float    csum    = 0.0f;
static float    lssum   = 0.0f;
static uint16_t lscnt   = 0u;
static float    rs      = 0.0f, ls = 0.0f;
static float    i_ref   = 0.0f;     /* Ls 段 95% 判据基准（上一轮实测稳态，首轮用 cavg[1]）*/
static uint8_t  t95_ok  = 0u;      /* 本轮 t95 是否有效 */
static uint32_t enc90   = 0u;      /* 保存 90° 电角定位时的编码器单圈计数，需容纳 21 位。 */
static volatile uint8_t idn_save_pending = 0u;   /* 预留保存请求，当前辨识结束保持为 0。 */

/***********************************************************
 * 函数名  Moto_Identify_TakeSaveFlag()
 * @brief  读取并清除辨识保存请求
 * @return 有待处理请求返回 1，否则返回 0。当前流程完成后不置位。
 ***********************************************************/
uint8_t Moto_Identify_TakeSaveFlag(void)
{
    if (idn_save_pending) { idn_save_pending = 0u; return 1u; }
    return 0u;
}

#define IDN_CURMAX    (0.35f)     /* 第二工作点的电流阈值，单位 A。 */
#define IDN_I1        (0.6f * IDN_CURMAX)   /* 第一工作点 0.21A */
#define IDN_UD_STEP   (0.0001f)   /* 每拍升压量，单位 V。 */
#define IDN_UD_MAX    (8.0f)      /* 电压上限 V */
#define IDN_WAIT      (4000u)     /* 稳定 0.2s */
#define IDN_AVG       (1000u)     /* 稳定后参与均值计算的样本数。 */
#define IDN_LS_REP    (30u)       /* 只累计到达 95% 阈值的有效轮次。 */
#define IDN_CTRL      (1.5f)      /* 保留系数，当前 Rs 由两工作点差分直接计算。 */
#define IDN_TIMEOUT   (400000u)   /* 20 s */

volatile float IDN_dbg_u     = 0.0f;
volatile float IDN_dbg_i1    = 0.0f;
volatile float IDN_dbg_i2    = 0.0f;
volatile float IDN_dbg_st    = 0.0f;
volatile float IDN_dbg_iref  = 0.0f;
volatile float IDN_dbg_lscnt = 0.0f;

/***********************************************************
 * 函数名  idn_fail()
 * @brief  结束异常辨识并撤销输出
 * 输出    设置失败结果并请求停机，防止异常分支持续施加激励。
 ***********************************************************/
static void idn_fail(void)
{
    ud = 0.0f; uq = 0.0f;
    VOFA_CalibResult = 13u;
    st = IDN_FAIL;
    IDN_dbg_u     = 0.0f;
    IDN_dbg_i1    = vset[0];
    IDN_dbg_i2    = vset[1];
    IDN_dbg_st    = (float)IDN_FAIL;
    IDN_dbg_iref  = i_ref;
    IDN_dbg_lscnt = (float)lscnt;
    /* 所有提前返回路径都要立即结束输出，避免下一次超时仍在提前返回。 */
    M0_Param.Id_tgt = M0_Param.Iq_tgt = 0.0f;
    M0_Param.spd_target_rpm = 0.0f;
    Moto_Set_Mode(IDLE_Mode);
}

/***********************************************************
 * 函数名  Moto_Identify_Start()
 * @brief  进入辨识模式并初始化工作点和计数器
 * 输出    清空本轮状态并请求启动，实际启动仍受电机状态机约束。
 ***********************************************************/
void Moto_Identify_Start(void)
{
    /* 先切模式（内部会置 moto_Stop），再清状态机，最后才开 moto_Start，避免 ISR 竞态读到旧终态 */
    Moto_Set_Mode(Identify_Mode);
    st = IDN_RES; flag = 0u; cflag = 0u;
    waitTim = 0u; total = 0u;
    ud = 0.0f; uq = 0.0f;
    vset[0] = vset[1] = 0.0f; cavg[0] = cavg[1] = 0.0f;
    csum = 0.0f; lssum = 0.0f; lscnt = 0u; rs = ls = 0.0f;
    i_ref = 0.0f; t95_ok = 0u;
    enc90 = 0u;
    IDN_dbg_u = 0.0f; IDN_dbg_i1 = 0.0f; IDN_dbg_i2 = 0.0f;
    IDN_dbg_st = (float)IDN_RES; IDN_dbg_iref = 0.0f; IDN_dbg_lscnt = 0.0f;
    M0_Param.Id_tgt = 0.0f;
    M0_Param.Iq_tgt = 0.0f;
    VOFA_CalibResult = 10u;
    Moto_Set_State(moto_Start);
}

/***********************************************************
 * 函数名  Moto_Identify_Abort()
 * @brief  由外部请求取消辨识
 * 输出    辨识模式下停止任务并报告中止状态。
 ***********************************************************/
void Moto_Identify_Abort(void)
{
    if (M0_Param.Mode == Identify_Mode)
    {
        ud = 0.0f; uq = 0.0f;
        IDN_dbg_u = 0.0f;
        Moto_Set_Mode(IDLE_Mode);
        (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
        VOFA_CalibResult = 12u;
    }
}

/***********************************************************
 * 函数名  Moto_Identify_Step()
 * @brief  推进电阻、电感、编码器对齐及结束阶段
 * 输出    依次更新 Rs、Ls、相关增益与观测器模型、方向和电角零点。
 * @note   第一拍检查母线。运行中监测超时、反馈和 αβ 电流幅值。
 ***********************************************************/
void Moto_Identify_Step(void)
{
    float id_raw;
    float vb;

    total++;
    if (total > IDN_TIMEOUT) { idn_fail(); return; }

    /* 母线护栏（第一拍）---- */
    vb = (float)ADC_Get_VBUS() / 4096.0f * 3.3f * 21.0f;
    if (total == 1u && (vb < 15.0f || vb > 40.0f)) { idn_fail(); return; }

    /* 测 Rs、Ls 时用编码器电角度投影到 d 轴，依赖已有方向和零点。
     * 编码器对齐时固定 wt = 0，分别沿 q、d 轴施加电压。 */
    Enc_Update();
    if (!Enc_IsHealthy())
    {
        idn_fail();
        g_stop_reason = 8u;
        return;
    }
    M0_Param.wt = (st == IDN_ENC) ? 0.0f : Moto_EncTheta();
    Moto_DSP(&M0_Param);
    id_raw = M0_Param.Id;            /* 阈值判据使用未滤波的 d 轴采样值。 */

    /* αβ 电流矢量幅值超过 0.45 A 时终止辨识，比较平方以省去开方。 */
    if (((M0_Param.Ialpha * M0_Param.Ialpha) + (M0_Param.Ibeta * M0_Param.Ibeta)) > (0.45f * 0.45f))
    {
        idn_fail();
        return;
    }

    switch (st)
    {
    /* ================= ① 电阻辨识 ================= */
    case IDN_RES:
        if (flag == 0u)
        {
            ud = 0.0f; uq = 0.0f; waitTim = 0u;
            flag = 1u;
        }
        if (flag == 1u)                       /* 升压到第一工作点 */
        {
            if (id_raw >= IDN_I1)
            {
                waitTim = 0u; csum = 0.0f;
                flag = 2u;
            }
            else
            {
                ud += IDN_UD_STEP;
                vset[0] = ud;
                if (ud > IDN_UD_MAX) { idn_fail(); return; }
            }
        }
        if (flag == 2u)                       /* 稳定 0.2s + 平均 */
        {
            waitTim++;
            if (waitTim > IDN_WAIT) { csum += M0_Param.Id; }
            if (waitTim >= IDN_WAIT + IDN_AVG)
            {
                cavg[0] = csum / (float)IDN_AVG;
                csum = 0.0f; waitTim = 0u;
                flag = 3u;
            }
        }
        if (flag == 3u)                       /* 继续升压到第二工作点 */
        {
            if (id_raw >= IDN_CURMAX)
            {
                waitTim = 0u; csum = 0.0f;
                flag = 4u;
            }
            else
            {
                ud += IDN_UD_STEP;
                vset[1] = ud;
                if (ud > IDN_UD_MAX) { idn_fail(); return; }
            }
        }
        if (flag == 4u)                       /* 稳定 + 平均 */
        {
            waitTim++;
            if (waitTim > IDN_WAIT) { csum += M0_Param.Id; }
            if (waitTim >= IDN_WAIT + IDN_AVG)
            {
                cavg[1] = csum / (float)IDN_AVG;
                csum = 0.0f; waitTim = 0u;
                flag = 5u;
            }
        }
        if (flag == 5u)                       /* 计算 Rs */
        {
            float di = cavg[1] - cavg[0];
            if (di < 0.03f || cavg[0] < 0.05f) { idn_fail(); return; }
            /* 等幅值 Clarke/Park 下稳态本身满足 Ud = Rs * Id，无需再除 1.5 */
            rs = (vset[1] - vset[0]) / di;
            if (rs < 0.2f || rs > 50.0f) { idn_fail(); return; }
            /* 按新旧电阻比调整电流积分增益，保持原带宽设定。 */
            if (M0_Param.Rs > 0.1f)
            {
                M0_Param.cur_ki *= (rs / M0_Param.Rs);
            }
            M0_Param.Rs = rs;
            ud = 0.0f; uq = 0.0f;
            flag = 0u; waitTim = 0u; lssum = 0.0f; lscnt = 0u;
            st = IDN_IND;
        }
        break;

    /* ② 电感辨识。按一阶响应 t95 ≈ 3L/R 估算 L，时间步长按 50 µs 计算。 */
    case IDN_IND:
        if (flag == 0u)                       /* 等电流归零 */
        {
            ud = 0.0f; uq = 0.0f;
            if (id_raw > -0.05f && id_raw < 0.05f)
            {
                if (i_ref < 0.05f) { i_ref = cavg[1]; }   /* 首轮兜底基准 */
                t95_ok = 0u; waitTim = 0u;
                flag = 1u;
            }
        }
        if (flag == 1u)                       /* 阶跃 + 计时到 95%（基准=实测稳态）*/
        {
            ud = vset[1];                     /* 复用 Rs 末态电压（原版）*/
            waitTim++;
            if (id_raw >= i_ref * 0.95f)      /* 原始值判据，基准是上一轮实测稳态 */
            {
                lssum += rs * 0.334f * 0.00005f * (float)waitTim;
                t95_ok = 1u;
                flag = 2u;                    /* 保持阶跃继续，测本轮稳态 */
            }
            else if (waitTim > IDN_WAIT)      /* 0.2s 没到 95% → 本轮 t95 作废 */
            {
                t95_ok = 0u;
                flag = 2u;
            }
        }
        if (flag == 2u)                       /* 保持阶跃，测稳态并更新基准 */
        {
            waitTim++;
            if (waitTim > (IDN_WAIT - 500u)) { csum += id_raw; }
            if (waitTim >= IDN_WAIT)
            {
                i_ref = csum * (1.0f / 500.0f);   /* 本轮实测稳态 → 下一轮判据基准 */
                csum  = 0.0f;
                ud    = 0.0f;
                waitTim = 0u;
                flag  = 0u;
                if (t95_ok) { lscnt++; }
                if (lscnt >= IDN_LS_REP) { flag = 3u; }
            }
        }
        if (flag == 3u)                       /* 求平均 */
        {
            ls = lssum * (1.0f / (float)IDN_LS_REP);
            if (ls < 1e-4f || ls > 0.1f) { idn_fail(); return; }
            /* 按电感比更新比例增益，并同步观测器模型。 */
            if (M0_Param.Ls > 1e-5f)
            {
                M0_Param.cur_kp *= (ls / M0_Param.Ls);
            }
            M0_Param.Ls = ls;
            SMO_SetParams(M0_Param.Rs, M0_Param.Ls);
            ud = 0.0f; uq = 0.0f;
            cflag = 0u; waitTim = 0u;
            st = IDN_ENC;
        }
        break;

    /* ③ 编码器对齐。用两次定位的最短有符号码差判断方向。 */
    case IDN_ENC:
        if (cflag == 0u)                      /* 90° 定位 */
        {
            ud = 0.0f;
            uq += IDN_UD_STEP;
            if (uq >= vset[1])
            {
                uq = 0.0f;
                enc90 = g_enc.raw;
                cflag = 1u;
            }
        }
        if (cflag == 1u)                      /* 0° 定位 */
        {
            uq = 0.0f;
            ud += IDN_UD_STEP;
            if (ud >= vset[1])
            {
                int32_t d;
                float mech, th;

                ud = 0.0f;
                /* 从 90° 到 0° 电角，若 e0 − e90 回绕后为负，取 enc_dir = +1，反之取 −1。 */
                d = (int32_t)g_enc.raw - (int32_t)enc90;
                if (d >  ENC_HALF_I) { d -= ENC_RES_I; }
                if (d < -ENC_HALF_I) { d += ENC_RES_I; }
                if (d == 0) { idn_fail(); return; }   /* 两次定位读数相同 → 编码器异常 */
                M0_Param.enc_dir = (d < 0) ? 1.0f : -1.0f;

                /* 0° 定位时，令 enc_dir × raw / ENC_RES_F × 2π × 极对数 + theta_off 对 2π 取模后为零。 */
                mech = ((float)g_enc.raw / ENC_RES_F) * _2PI;
                mech *= M0_Param.enc_dir;
                if (mech < 0.0f) { mech += _2PI; }
                th = mech * M0_Param.Pole;
                th = th - _2PI * (float)((uint32_t)(th * 0.15915494f));
                if (th >= _2PI) { th -= _2PI; }
                if (th <  0.0f) { th += _2PI; }
                M0_Param.theta_off = (th > 0.0f) ? (_2PI - th) : 0.0f;

                M0_Param.calib_ok = 1u;
                /* 成功后保留 RAM 结果，需单独请求保存。 */
                idn_save_pending = 0u;

                st = IDN_DONE;
            }
        }
        break;

    case IDN_DONE:
    case IDN_FAIL:
    default:
        if (M0_Param.Mode == Identify_Mode)
        {
            M0_Param.Id_tgt = 0.0f;
            M0_Param.Iq_tgt = 0.0f;
            M0_Param.spd_target_rpm = 0.0f;
            Moto_Set_Mode(IDLE_Mode);
            (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
        }
        break;
    }

    /* 辨识组 8 的 IDN_dbg_i1、IDN_dbg_i2 实际记录两个工作点的电压 vset，单位 V。 */
    IDN_dbg_u     = ud + uq;
    IDN_dbg_i1    = vset[0];
    IDN_dbg_i2    = vset[1];
    IDN_dbg_st    = (float)st;
    IDN_dbg_iref  = i_ref;
    IDN_dbg_lscnt = (float)lscnt;

    if (M0_Param.State != moto_Start) { return; }
    /* 输出：wt=0 时 InvPark: Ualpha=Ud, Ubeta=Uq ---- */
    M0_Param.Id_tgt = 0.0f;
    M0_Param.Iq_tgt = 0.0f;
    M0_Param.Ud = ud;
    M0_Param.Uq = uq;
    Moto_upDate(&M0_Param);

    if (st == IDN_DONE)      { VOFA_CalibResult = 11u; }
    else if (st == IDN_FAIL) { VOFA_CalibResult = 13u; }
    else                     { VOFA_CalibResult = 10u; }
}
