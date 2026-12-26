#include "Moto_Identify.h"
#include "Moto.h"
#include "Moto_Task.h"
#include "vofa.h"
#include "Calib.h"
#include "SMO.h"        /*辨识完要同步观测器模型参数（SMO_SetParams） */
#include <math.h>

/* 三段状态机（motor_identify.c 移植）：注入电压 → 测响应 → 算 Rs/Ls */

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
static uint32_t enc90   = 0u;      /*uint16→uint32，存 21 位 enc_raw 会截断 */
static volatile uint8_t idn_save_pending = 0u;   /* 待主循环保存 Flash */

uint8_t Moto_Identify_TakeSaveFlag(void)
{
    if (idn_save_pending) { idn_save_pending = 0u; return 1u; }
    return 0u;
}

#define IDN_CURMAX    (0.35f)     /* 最大辨识电流 A（限流 0.5A 内）*/
#define IDN_I1        (0.6f * IDN_CURMAX)   /* 第一工作点 0.21A */
#define IDN_UD_STEP   (0.0001f)   /* 2 V/s @20kHz（原版步长）*/
#define IDN_UD_MAX    (8.0f)      /* 电压上限 V */
#define IDN_WAIT      (4000u)     /* 稳定 0.2s */
#define IDN_AVG       (1000u)     /* 平均点数（原版 100，这里 1000 更稳）*/
#define IDN_LS_REP    (30u)       /* 电感重复次数（原版 100；本版每轮含 0.2s 稳态测量，30 轮≈6s）*/
#define IDN_CTRL      (1.5f)      /* d 轴路径系数（R+R∥R）*/
#define IDN_TIMEOUT   (400000u)   /* 20 s */

volatile float IDN_dbg_u     = 0.0f;
volatile float IDN_dbg_i1    = 0.0f;
volatile float IDN_dbg_i2    = 0.0f;
volatile float IDN_dbg_st    = 0.0f;
volatile float IDN_dbg_iref  = 0.0f;
volatile float IDN_dbg_lscnt = 0.0f;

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

void Moto_Identify_Step(void)
{
    float id_raw;
    float vb;

    total++;
    if (total > IDN_TIMEOUT) { idn_fail(); return; }

    /* 母线护栏（第一拍）---- */
    vb = (float)ADC_Get_VBUS() / 4096.0f * 3.3f * 21.0f;
    if (total == 1u && (vb < 15.0f || vb > 40.0f)) { idn_fail(); return; }

    /* ---- 采样与角度 ----
     * Rs/Ls 段改用【编码器真实 d 轴】（Moto_EncTheta，含 theta_off）——
     * 电流响应 → 电流"提前"到 95% → L 被低估一半（2.8 vs 5.3mH）。
     * 编码器对齐段仍强制 wt=0（那两段本来就要人为构造 90°/0° 磁场）。
     * ⚠ 依赖 theta_off 有效（0x54 或上次辨识结果），否则 d 轴方向偏。 */
    Enc_Update();
    if (!Enc_IsHealthy())
    {
        idn_fail();
        g_stop_reason = 8u;
        return;
    }
    M0_Param.wt = (st == IDN_ENC) ? 0.0f : Moto_EncTheta();
    Moto_DSP(&M0_Param);
    id_raw = M0_Param.Id;            /* 原始值，不滤波（原版做法） */

    /* 过流保护（限流 0.5A 内）：用 αβ 电流矢量模长平方，任意转子电角度均有效 */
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
            /*辨识出新 Rs 后【电流环 Ki 必须跟着改】。
             * Ki = 2π·fc·R·Ts 是按 R 派生的 —— 只改 M0_Param.Rs 不改 cur_ki，
             * 极点零点对消就失配（辨识出 7.5Ω 仍用 5.35Ω 的 Ki → 差 1.4 倍）。
             * 按比例缩放 = 保持用户当前带宽（0x44 调过的值不会被冲掉）。 */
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

    /* ================= ② 电感辨识（原版结构）================= */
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
            /*Kp = 2π·fc·L 也是按 L 派生的，一起缩放（保持带宽）；
             * SMO 的模型参数同步更新（SMO.h 里写着"0x5D 辨识后在线更新"，
             * 原来这里根本没调 SMO_SetParams，观测器一直在用旧的 5.32mH）。 */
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

    /* ================= ③ 编码器对齐（原版移植）=================
     * 90° 电角定位：wt=0 时施加 Uq（InvPark 后矢量在 q 轴=90°）
     * 0°  电角定位：施加 Ud（矢量在 d 轴=0°）
     * 两次的编码器差值 → enc_dir；0° 定位时的编码器角 → theta_off */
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
                /* 90° → 0°：转子反向转 90°电角（=292 码机械）。
                 * d = e0 − e90：负 → 编码器随电角正方向增加（dir=+1）
                 * 正 → 编码器反向（dir=−1） */
                d = (int32_t)g_enc.raw - (int32_t)enc90;
                if (d >  ENC_HALF_I) { d -= ENC_RES_I; }
                if (d < -ENC_HALF_I) { d += ENC_RES_I; }
                if (d == 0) { idn_fail(); return; }   /* 两次定位读数相同 → 编码器异常 */
                M0_Param.enc_dir = (d < 0) ? 1.0f : -1.0f;

                /* theta_off：0° 定位时 wt 必须 = 0
                 * wt = enc_dir×(enc/16384)×2π×Pole + theta_off ≡ 0 (mod 2π) */
                mech = ((float)g_enc.raw / ENC_RES_F) * _2PI;
                mech *= M0_Param.enc_dir;
                if (mech < 0.0f) { mech += _2PI; }
                th = mech * M0_Param.Pole;
                th = th - _2PI * (float)((uint32_t)(th * 0.15915494f));
                if (th >= _2PI) { th -= _2PI; }
                if (th <  0.0f) { th += _2PI; }
                M0_Param.theta_off = (th > 0.0f) ? (_2PI - th) : 0.0f;

                M0_Param.calib_ok = 1u;
                /* 诊断：辨识完成【不自动存 Flash】。 */
                idn_save_pending = 0u;   /* 诊断期：不自动保存 */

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

    /* 调试量 ---- */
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
    /* VOFA 上报已由 Moto_Handler() 末尾统一调用，此处不再重复调用 */

    if (st == IDN_DONE)      { VOFA_CalibResult = 11u; }
    else if (st == IDN_FAIL) { VOFA_CalibResult = 13u; }
    else                     { VOFA_CalibResult = 10u; }
}
