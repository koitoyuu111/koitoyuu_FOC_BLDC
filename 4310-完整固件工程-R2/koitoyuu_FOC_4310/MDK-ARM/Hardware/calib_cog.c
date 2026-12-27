/*============================================================================
 * 文件    calib_cog.c    齿槽标定与补偿
 *
 * 函数索引
 *   Cog_BitSet()                       置位指定格的覆盖标记
 *   Cog_BitClear()                     清除覆盖标记
 *   Cog_BitGet()                       查询指定格是否有样本
 *   Cog_State()                        读取标定阶段
 *   Cog_AutoBusy()                     判断标定是否正在执行
 *   Cog_Idx()                          读取当前查表索引
 *   Cog_Bin()                          读取标定进度对应的格号
 *   Cog_Raw()                          读取量化表项
 *   Cog_Bad()                          读取缺格数或超时标志
 *   Cog_Amp()                          读取补偿峰值（A）
 *   Cog_BinsCovered()                  查询当前方向的覆盖格数
 *   Cog_AddSample()                    累加一格的电流和样本数
 *   Cog_TakeSaveFlag()                 取走一次保存请求
 *   Cog_Slope()                        计算保形插值的局部斜率
 *   Cog_Comp()                         按机械角插值得到补偿电流（A）
 *   Cog_ClearPassBuf()                 清理单趟采样缓存
 *   Cog_Clear()                        清理全程统计状态
 *   Cog_SaveForwardPass()              压缩保存正向均值和覆盖位图
 *   Cog_BinToAngTgt()                  把格号换算为逐点保持目标
 *   Cog_CleanupAndStop()               停机并恢复标定前的配置
 *   Cog_StartAuto()                    选择扫描或逐点路径并启动
 *   Cog_Abort()                        撤销标定并清理现场
 *   Cog_AutoPoll()                     按毫秒节拍采集、换向、计算和发布结果
 ============================================================================*/

/* calib_cog.c  按机械角标定齿槽电流，支持连续扫描和逐点保持。
 * Cog_AutoPoll 处在主循环，合并正反向样本，沿圆周线性补缺，去均值、平滑并量化。
 * Cog_Comp 处在控制路径，以格中心为基准做周期保形三次插值，返回前馈电流（A）。
 * 计算完成只发布保存请求，主循环消费请求后调用 Calib_Save。 */

#include "Calib.h"
#include "Moto.h"
#include "Moto_Task.h"
#include "vofa.h"
#include <math.h>

/* 齿槽表 1024 点/机械圈：每 bin 码数 = ENC_RES / 1024 = 2048 */
#define COG_BIN             (ENC_RES / COG_N)                        /* 2048  */
#define COG_BIN_MASK        ((uint32_t)(COG_BIN - 1u))               /* 0x7FF */
#define COG_BIN_HALF        ((int32_t)(COG_BIN >> 1))                /* 1024  */
#define COG_WIN             ((int32_t)(COG_SAMP_WIN * (COG_BIN / 32u)))
/* 相位超前最大前推 4 个 bin（8192 码 = 1.4°） */
#define COG_ADV_MAX         ((int32_t)(COG_BIN * 4u))
/* 有效齿槽最小峰值门限（低于 3 mA 视为电机未动或纯噪声） */
#define COG_MIN_PEAK_A      (0.003f)

/* ---- 齿槽表（RAM 镜像，同时写入 Flash 第 63 页 0x040 偏移）---- */
Cog_Data g_cog;                             /* 非 static：calib_flash.c 要读写 */

/* ---- 正反向复用 g_acc 和 g_cnt。换向前将正向均值量化存放。---- */
static float    g_acc[COG_N];               /* 4096 B：浮点累加器（A），复用正/反转与算表 */
static uint16_t g_cnt[COG_N];               /* 2048 B：每 bin 样本数 */
static volatile uint16_t g_covered;         /* 主循环发布，ADC ISR 只读 */
static uint32_t g_cog_losses;               /* 标定起点的反馈失效次数 */
static int16_t  g_mean_f[COG_N];            /* 2048 B：正转均值缓存（0.1 mA/LSB，±3.27 A） */
static uint8_t  g_has_f[COG_N / 8u];        /*  128 B：正转有效 bin 位图 */

static uint8_t  g_cog_st      = COG_ST_IDLE;
static uint32_t g_cog_tmr     = 0u;
static uint32_t g_cog_rev     = 0u;
static volatile uint8_t g_cog_need_save = 0u;
static uint8_t  g_cog_cleaned = 0u;
static uint8_t  g_cog_settled = 0u;
static int32_t  g_cog_ang     = 0;
static uint32_t g_cog_last    = 0u;
static uint8_t  g_cog_sub     = 0u;
static uint16_t g_cog_sub_tmr = 0u;    /* 逐点等待上限 1000 拍 */
static uint8_t  g_cog_sub_set = 0u;
static uint16_t g_cog_bin     = 0u;
static int8_t   g_cog_dir     = +1;
static uint16_t g_cog_decim   = 0u;
static uint16_t g_cog_idx     = 0u;
static int16_t  g_cog_raw     = 0;
static uint8_t  g_cog_bad     = 0u;

/* 标定现场备份，结束/中止/失败统一还原 */
static uint8_t  g_cog_bk_spd_en      = 0u;
static uint8_t  g_cog_bk_ang_en      = ANG_EN_DEF;
static float    g_cog_bk_ang_kp      = ANG_KP_DEF;
static float    g_cog_bk_ang_spd_max = ANG_SPD_MAX_DEF;
static float    g_cog_bk_ang_rpm_th  = ANG_RPM_TH_DEF;


/* ---- 位图小工具 ---- */
/* 函数名  Cog_BitSet()    功能  置位指定格的覆盖标记 */
static inline void Cog_BitSet(uint8_t *bm, uint16_t i)
{
    bm[i >> 3] |= (uint8_t)(1u << (i & 7u));
}

/* 函数名  Cog_BitClear()    功能  清除覆盖标记 */
static inline void Cog_BitClear(uint8_t *bm, uint16_t i)
{
    bm[i >> 3] &= (uint8_t)~(1u << (i & 7u));
}

/* 函数名  Cog_BitGet()    功能  查询指定格是否有样本 */
static inline uint8_t Cog_BitGet(const uint8_t *bm, uint16_t i)
{
    return (uint8_t)((bm[i >> 3] >> (i & 7u)) & 1u);
}


/* ---- 上报接口 ---- */
/* 函数名  Cog_State()    功能  读取标定阶段 */
uint8_t  Cog_State(void)    { return g_cog_st; }
/* 函数名  Cog_AutoBusy()    功能  判断标定是否正在执行 */
uint8_t  Cog_AutoBusy(void) { return ((g_cog_st >= COG_ST_PREP) && (g_cog_st <= COG_ST_CALC)) ? 1u : 0u; }
/* 函数名  Cog_Idx()    功能  读取当前查表索引 */
uint16_t Cog_Idx(void)      { return g_cog_idx; }
/* 函数名  Cog_Bin()    功能  读取标定进度对应的格号 */
uint16_t Cog_Bin(void)      { return g_cog_bin; }
/* 函数名  Cog_Raw()    功能  读取量化表项 */
int16_t  Cog_Raw(void)      { return g_cog_raw; }
/* 函数名  Cog_Bad()    功能  读取缺格数或超时标志 */
uint8_t  Cog_Bad(void)      { return g_cog_bad; }
/* 函数名  Cog_Amp()    功能  读取补偿峰值（A） */
float    Cog_Amp(void)      { return g_cog.amp_a; }

/* 组 7 从 ADC 中断读取，不在中断里扫描整表。 */
/* 函数名  Cog_BinsCovered()    功能  查询当前方向的覆盖格数 */
uint16_t Cog_BinsCovered(void)
{
    return g_covered;
}

/* 两条采样路径共用同一计数规则，每方向只在首次命中时增加覆盖数。 */
/* 函数名  Cog_AddSample()    功能  累加一格的电流和样本数 */
static void Cog_AddSample(uint16_t idx, float iq)
{
    if (g_cnt[idx] < 60000u)
    {
        g_acc[idx] += iq;
        if (++g_cnt[idx] == 1u) { g_covered++; }
    }
}


/* 主循环消费"待写 Flash"标志 */
/* 函数名  Cog_TakeSaveFlag()    功能  取走一次保存请求 */
uint8_t Cog_TakeSaveFlag(void)
{
    if (g_cog_need_save == 0u) { return 0u; }
    g_cog_need_save = 0u;
    return 1u;
}


/* ============================================================================
 *  运行时查表：21 位机械角 → bin 中心对齐保形三次插值 → 补偿电流 A
 *  在 20 kHz 电流环 ISR 中调用，无整表循环。
 * ==========================================================================*/
/* 单调三次插值使用较小的割线斜率，避免放大齿槽表中的量化峰值。 */
/* 函数名  Cog_Slope()    功能  计算保形插值的局部斜率 */
static float Cog_Slope(float a,float b)
{
    if (a*b<=0.0f) return 0.0f;
    return fabsf(a)<fabsf(b)?a:b;
}
/* 函数名  Cog_Comp()    功能  按机械角插值得到补偿电流（A） */
float Cog_Comp(void)
{
    int32_t  code;
    uint32_t ucode;
    uint16_t idx0, idx1;
    float    frac;
    float    v_interp;
    float    comp;

    if ((Enc_IsHealthy() == 0u) || (Cog_IsValid() == 0u))
    {
        g_cog_raw = 0;
        return 0.0f;
    }

    code = (int32_t)g_enc.raw;

#if COG_COMP_ADVANCE
    /* 相位延迟超前校正：g_enc.rpm 与 g_enc.raw 均为编码器物理方向，直接同号前推 */
    {
        int32_t adv = (int32_t)(g_enc.rpm * ((float)M0_Param.cog_delay_us * (ENC_RES_F / 60000000.0f)));
        if (adv >  COG_ADV_MAX) { adv =  COG_ADV_MAX; }
        if (adv < -COG_ADV_MAX) { adv = -COG_ADV_MAX; }
        code += adv;
    }
#endif

    /* 减半个 bin 对齐采样 bin 中心，消除 0.5 bin（约 30° 齿槽相位）系统偏差 */
    ucode = (uint32_t)(code - COG_BIN_HALF) & (ENC_RES - 1u);
    idx0  = (uint16_t)(ucode >> ENC_COG_SHIFT);
    idx1  = (uint16_t)((idx0 + 1u) & (COG_N - 1u));
    frac  = (float)(ucode & COG_BIN_MASK) * (1.0f / (float)COG_BIN);

    {
        float a=g_cog.tab[idx0], b=g_cog.tab[idx1], d=b-a;
        float m0=Cog_Slope(a-g_cog.tab[(idx0+COG_N-1u)&(COG_N-1u)],d);
        float m1=Cog_Slope(d,g_cog.tab[(idx1+1u)&(COG_N-1u)]-b);
        v_interp=a+frac*(m0+frac*(3*d-2*m0-m1+frac*(m0+m1-2*d)));
    }
    g_cog_idx = idx0;
    g_cog_raw = g_cog.tab[idx0];

    comp = v_interp * g_cog.lsb_a * ((float)M0_Param.cog_permille*0.001f);

    return comp;
}


/* ---- 内部：清当前方向累加器 ---- */
/* 函数名  Cog_ClearPassBuf()    功能  清理单趟采样缓存 */
static void Cog_ClearPassBuf(void)
{
    uint16_t i;

    for (i = 0u; i < COG_N; i++)
    {
        g_acc[i] = 0.0f;
        g_cnt[i] = 0u;
    }
    g_covered = 0u;
}


/* ---- 内部：清全部标定状态 ---- */
/* 函数名  Cog_Clear()    功能  清理全程统计状态 */
static void Cog_Clear(void)
{
    uint16_t i;

    Cog_ClearPassBuf();
    for (i = 0u; i < COG_N; i++)
    {
        g_mean_f[i] = 0;
    }
    for (i = 0u; i < (COG_N / 8u); i++)
    {
        g_has_f[i] = 0u;
    }

    M0_Param.cog_en = 0u;
    g_cog_rev     = 0u;
    g_cog_ang     = 0;
    g_cog_tmr     = 0u;
    g_cog_bad     = 0u;
    g_cog_settled = 0u;
    g_cog_sub     = 0u;
    g_cog_sub_tmr = 0u;
    g_cog_sub_set = 0u;
    g_cog_bin     = 0u;
    g_cog_dir     = +1;
    g_cog_decim   = 0u;
    g_cog_cleaned = 0u;
}


/* ---- 内部：将正转段浮点均值压缩存入 g_mean_f[]（0.1 mA/LSB）---- */
/* 函数名  Cog_SaveForwardPass()    功能  压缩保存正向均值和覆盖位图 */
static void Cog_SaveForwardPass(void)
{
    uint16_t i;

    for (i = 0u; i < COG_N; i++)
    {
        if (g_cnt[i] >= COG_SAMP_MIN)
        {
            float mf = (g_acc[i] / (float)g_cnt[i]) * (1.0f / COG_MEAN_LSB_A);
            float mr = (mf >= 0.0f) ? (mf + 0.5f) : (mf - 0.5f);
            if (mr >  32000.0f) { mr =  32000.0f; }
            if (mr < -32000.0f) { mr = -32000.0f; }
            g_mean_f[i] = (int16_t)mr;
            Cog_BitSet(g_has_f, i);
        }
        else
        {
            g_mean_f[i] = 0;
            Cog_BitClear(g_has_f, i);
        }
    }
}


/* ---- 内部：逐点模式将 raw bin 中心角折算到 enc_dir 对齐的机械角 ---- */
/* 函数名  Cog_BinToAngTgt()    功能  把格号换算为逐点保持目标 */
static float Cog_BinToAngTgt(uint16_t bin)
{
    float raw_rad = ((float)bin + 0.5f) * (_2PI / (float)COG_N);

    if (M0_Param.enc_dir < 0.0f)
    {
        return foc_wrap_2pi(_2PI - raw_rad);
    }
    return raw_rad;
}


/* ---- 内部：统一清理现场并停机（供 CALC 存盘前及终态共用）---- */
/* 函数名  Cog_CleanupAndStop()    功能  停机并恢复标定前的配置 */
static void Cog_CleanupAndStop(void)
{
    if (g_cog_cleaned != 0u)
    {
        return;
    }

    /* 先停车，再恢复控制参数，避免 ADC 中断用到半套标定参数。 */
    if (g_stop_reason == 0u) { g_stop_reason = 5u; }
    Moto_Set_State(moto_Stop);
    Moto_Set_Mode(IDLE_Mode);
    M0_Param.cog_hold_iq    = 0.0f;
    M0_Param.spd_target_rpm = 0.0f;
    M0_Param.cog_cal        = 0u;
    M0_Param.spd_integ      = 0.0f;
    M0_Param.spd_ref        = 0.0f;
    M0_Param.Iq_tgt         = 0.0f;

    /* 还原用户原有速度环 / 角度环参数 */
    M0_Param.spd_en      = g_cog_bk_spd_en;
    M0_Param.ang_en      = g_cog_bk_ang_en;
    M0_Param.ang_kp      = g_cog_bk_ang_kp;
    M0_Param.ang_spd_max = g_cog_bk_ang_spd_max;
    M0_Param.ang_rpm_th  = g_cog_bk_ang_rpm_th;

    g_cog_tmr     = 0u;
    g_cog_cleaned = 1u;
}


/***********************************************************
* 函数名  Cog_StartAuto()
 * @brief  启动自动标定（命令 0x38）
***********************************************************/
void Cog_StartAuto(uint8_t spin)
{
    uint32_t losses = g_enc.losses;
    if (Enc_IsHealthy() == 0u) { return; }
    if (Cog_AutoBusy() != 0u)
    {
        return;                                 /* 已经在跑了 */
    }
    if (Calib_AutoBusy() != 0u)
    {
        return;                                 /* 零点自动标定在跑：别抢电机 */
    }

    /* 备份现场，标定结束统一还原 */
    g_cog_bk_spd_en      = (uint8_t)M0_Param.spd_en;
    g_cog_bk_ang_en      = (uint8_t)M0_Param.ang_en;
    g_cog_bk_ang_kp      = M0_Param.ang_kp;
    g_cog_bk_ang_spd_max = M0_Param.ang_spd_max;
    g_cog_bk_ang_rpm_th  = M0_Param.ang_rpm_th;

    Cog_Clear();
    g_cog_losses = losses;
    M0_Param.cog_spin = (uint8_t)((spin != 0u) ? 1u : 0u);
    g_cog_st = COG_ST_PREP;
}


/***********************************************************
* 函数名  Cog_Abort()
 * @brief  中止标定
***********************************************************/
void Cog_Abort(void)
{
    if (Cog_AutoBusy() == 0u)
    {
        return;
    }
    /* 同步清理，避免下一次 1 ms 轮询覆盖随后收到的手动模式命令。 */
    Cog_CleanupAndStop();
    g_cog_st  = COG_ST_ABORT;
}


/* ============================================================================
 *  标定状态机（由主循环按 1 kHz / 1 ms 推进）
 * ==========================================================================*/
/* 函数名  Cog_AutoPoll()    功能  按毫秒节拍采集、换向、计算和发布结果 */
void Cog_AutoPoll(void)
{
    int32_t  d;
    uint16_t idx;
    int32_t  lo;

    /* 即便 DMA 已在两次主循环之间恢复，失效过的标定也不得续跑。 */
    if (Cog_AutoBusy() != 0u)
    {
        uint8_t starting = (uint8_t)((g_cog_st == COG_ST_PREP) && (g_cog_tmr == 0u));
        if ((Enc_IsHealthy() == 0u) || (g_cog_losses != g_enc.losses) ||
            ((starting == 0u) && ((M0_Param.State != moto_Start) || (M0_Param.Mode != Speed_Mode))))
        {
            Cog_Abort();
        }
    }

    switch (g_cog_st)
    {
    /* ---- 1. 准备：进入有感闭环 Speed_Mode 并停稳 ---- */
    case COG_ST_PREP:
        if (g_cog_tmr == 0u)
        {
            Moto_Set_Mode(Speed_Mode);              /* 强制先停机、归位 CUR_ANG_ENC、钉 ang_tgt */
            Moto_Current_Reset();

            M0_Param.spd_target_rpm = 0.0f;
            M0_Param.spd_en         = 1u;
            M0_Param.ang_en         = 1u;
            M0_Param.ang_kp         = ANG_KP_DEF;   /* 防止用户曾发 0x34 0 将 ang_kp 清零 */
            M0_Param.ang_spd_max    = ANG_SPD_MAX_DEF;
            if (M0_Param.ang_rpm_th < (COG_SPIN_RPM + 5.0f))
            {
                M0_Param.ang_rpm_th = COG_SPIN_RPM + 10.0f;
            }

            M0_Param.spd_integ   = 0.0f;
            M0_Param.cog_cal     = 1u;              /* 标定期间关闭前馈，避免自污染 */
            /* 连续扫描模式绝不垫底（防削顶齿槽波形）；仅逐点模式保留垫底 */
            M0_Param.cog_hold_iq = (M0_Param.cog_spin != 0u) ? 0.0f : COG_HOLD_IQ;
            M0_Param.ang_tgt     = Enc_MechRadDir(M0_Param.enc_dir);

            Moto_Set_State(moto_Start);

            g_cog_last    = g_enc.raw;
            g_cog_ang     = 0;
            g_cog_sub     = 0u;
            g_cog_sub_tmr = 0u;
            g_cog_bin     = 0u;
        }

        g_cog_tmr++;
        /* 等电机停稳：至少 0.3 s 且 |转速| < 3 rpm，最长 2 s */
        if (((g_cog_tmr > (COG_TICK_HZ * 3u / 10u)) && (fabsf(g_enc.rpm) < 3.0f))
            || (g_cog_tmr > (COG_TICK_HZ * 2u)))
        {
            g_cog_tmr     = 0u;
            g_cog_bin     = 0u;
            g_cog_rev     = 0u;
            g_cog_sub     = 0u;
            g_cog_decim   = 0u;
            g_cog_settled = 0u;
            g_cog_last    = g_enc.raw;
            g_cog_ang     = 0;
            g_cog_dir     = +1;

            if (M0_Param.cog_spin != 0u)
            {
                g_cog_st = COG_ST_SPIN_F;
            }
            else
            {
                M0_Param.ang_tgt = Cog_BinToAngTgt(0u);
                g_cog_st         = COG_ST_POINT;
            }
        }
        break;

    /* ---- 2. 有感闭环连续扫描（正转 / 反转共用）---- */
    case COG_ST_SPIN_F:
    {
        const uint8_t fwd = (uint8_t)((g_cog_dir > 0) ? 1u : 0u);

        /* ① 进入本方向首拍：在 Speed_Mode 闭环下启动位置斜坡匀速扫描 */
        if (g_cog_sub == 0u)
        {
            Cog_ClearPassBuf();
            M0_Param.ang_tgt        = Enc_MechRadDir(M0_Param.enc_dir);
            M0_Param.spd_target_rpm = (float)g_cog_dir * COG_SCAN_RPM;
            g_cog_sub     = 1u;
            g_cog_settled = 0u;
            g_cog_rev     = 0u;
            g_cog_ang     = 0;
            g_cog_tmr     = 0u;
            g_cog_last    = g_enc.raw;
        }

        g_cog_tmr++;

        /* ② 起步稳速等待：稳速后再清圈数基准，确保每个 bin 完整采样 COG_REVS 圈 */
        if (g_cog_settled == 0u)
        {
            if (g_cog_tmr >= (uint32_t)((uint32_t)COG_SCAN_SETTLE_MS * COG_TICK_HZ / 1000u))
            {
                g_cog_settled = 1u;
                g_cog_last    = g_enc.raw;
                g_cog_ang     = 0;
                g_cog_rev     = 0u;
            }
        }
        else
        {
            uint32_t raw_now = g_enc.raw;
            float    iq_samp = M0_Param.Iq_tgt;

            /* ③ 按真实编码器增量累计机械圈数 */
            d = (int32_t)raw_now - (int32_t)g_cog_last;
            if (d >  ENC_HALF_I) { d -= ENC_RES_I; }
            if (d < -ENC_HALF_I) { d += ENC_RES_I; }
            g_cog_last = raw_now;
            g_cog_ang += d;
            if (g_cog_ang >=  ENC_RES_I) { g_cog_ang -= ENC_RES_I; g_cog_rev++; }
            if (g_cog_ang <= -ENC_RES_I) { g_cog_ang += ENC_RES_I; g_cog_rev++; }

            /* ④ 1 kHz 采样：按原始编码器角归 bin，全浮点累加零截断 */
            if (!(iq_samp == iq_samp)) { iq_samp = 0.0f; }
            if (iq_samp >  1.5f) { iq_samp =  1.5f; }
            if (iq_samp < -1.5f) { iq_samp = -1.5f; }

            idx = (uint16_t)(raw_now >> ENC_COG_SHIFT);
            Cog_AddSample(idx, iq_samp);
            g_cog_bin   = idx;
            VOFA_CogRaw = iq_samp;
        }

        /* ⑤ 采满圈数 → 平滑闭环停车；超时 → FAIL */
        if (g_cog_rev >= (uint32_t)COG_REVS)
        {
            M0_Param.spd_target_rpm = 0.0f;
            if (fwd != 0u)
            {
                Cog_SaveForwardPass();
                g_cog_st = COG_ST_STOP1;
            }
            else
            {
                g_cog_st = COG_ST_STOP2;
            }
            g_cog_tmr = 0u;
        }
        else if (g_cog_tmr > (uint32_t)((uint32_t)COG_SCAN_TIMEOUT_MS * COG_TICK_HZ / 1000u))
        {
            M0_Param.spd_target_rpm = 0.0f;
            g_cog_bad = 255u;
            g_cog_st  = COG_ST_FAIL;
        }
        break;
    }

    /* ---- 3. 逐点位置保持法（备用，已修正 enc_dir 与复用缓存）---- */
    case COG_ST_POINT:
    {
        const uint8_t fwd = (uint8_t)((g_cog_dir > 0) ? 1u : 0u);

        d = (int32_t)g_enc.raw - (int32_t)g_cog_last;
        if (d >  ENC_HALF_I) { d -= ENC_RES_I; }
        if (d < -ENC_HALF_I) { d += ENC_RES_I; }
        g_cog_last = g_enc.raw;
        g_cog_ang += d;
        if (g_cog_ang >=  ENC_RES_I) { g_cog_ang -= ENC_RES_I; g_cog_rev++; }
        if (g_cog_ang <= -ENC_RES_I) { g_cog_ang += ENC_RES_I; g_cog_rev++; }

        if (g_cog_sub == 0u)
        {
            g_cog_sub_tmr++;
            if ((fabsf(M0_Param.ang_err) < COG_SETTLE_ANG)
                && (fabsf(g_enc.rpm) < COG_SETTLE_RPM))
            {
                g_cog_sub_set++;
            }
            else
            {
                g_cog_sub_set = 0u;
            }

            if ((g_cog_sub_set >= COG_SETTLE_MIN_TICK)
                || ((g_cog_sub_tmr > (COG_SETTLE_MAX_MS * COG_TICK_HZ / 1000u))
                    && (fabsf(M0_Param.ang_err) < COG_HOLD_ANG))
                || (g_cog_sub_tmr > COG_TICK_HZ))
            {
                g_cog_sub     = 1u;
                g_cog_sub_tmr = 0u;
                g_cog_decim   = 0u;
            }
        }
        else
        {
            g_cog_sub_tmr++;
            g_cog_decim++;

            if (g_cog_decim >= 2u)
            {
                uint32_t raw_now = g_enc.raw;
                g_cog_decim = 0u;
                idx = (uint16_t)(raw_now >> ENC_COG_SHIFT);
                lo  = (int32_t)(raw_now & COG_BIN_MASK);

                if ((lo >= (COG_BIN_HALF - COG_WIN)) &&
                    (lo <= (COG_BIN_HALF + COG_WIN)) &&
                    (fabsf(M0_Param.ang_err) < COG_HOLD_ANG) &&
                    (fabsf(g_enc.rpm) < COG_SETTLE_RPM))
                {
                    float iq_samp = M0_Param.Iq;
                    if (!(iq_samp == iq_samp)) { iq_samp = 0.0f; }
                    if (iq_samp >  1.5f) { iq_samp =  1.5f; }
                    if (iq_samp < -1.5f) { iq_samp = -1.5f; }

                    Cog_AddSample(idx, iq_samp);
                    VOFA_CogRaw = iq_samp;
                }
            }

            if (g_cog_sub_tmr >= (COG_HOLD_MS * COG_TICK_HZ / 1000u))
            {
                g_cog_sub     = 0u;
                g_cog_sub_tmr = 0u;
                g_cog_sub_set = 0u;
                g_cog_bin     = (uint16_t)((g_cog_bin + g_cog_dir + COG_N) % COG_N);
                M0_Param.ang_tgt = Cog_BinToAngTgt(g_cog_bin);
            }
        }

        if (g_cog_rev >= (uint32_t)COG_REVS)
        {
            M0_Param.spd_target_rpm = 0.0f;
            if (fwd != 0u)
            {
                Cog_SaveForwardPass();
                g_cog_st = COG_ST_STOP1;
            }
            else
            {
                g_cog_st = COG_ST_STOP2;
            }
            g_cog_tmr = 0u;
        }
        break;
    }

    /* ---- 4. 正转结束停稳 → 切换反转 ---- */
    case COG_ST_STOP1:
        g_cog_tmr++;
        if (g_cog_tmr > COG_TICK_HZ)            /* 1 s 停稳 */
        {
            g_cog_tmr     = 0u;
            g_cog_ang     = 0;
            g_cog_rev     = 0u;
            g_cog_dir     = -1;
            g_cog_bin     = COG_N - 1u;
            g_cog_sub     = 0u;
            g_cog_sub_tmr = 0u;
            g_cog_sub_set = 0u;
            g_cog_decim   = 0u;
            g_cog_settled = 0u;
            g_cog_last    = g_enc.raw;

            if (M0_Param.cog_spin != 0u)
            {
                g_cog_st = COG_ST_SPIN_F;
            }
            else
            {
                Cog_ClearPassBuf();
                M0_Param.ang_tgt = Cog_BinToAngTgt(COG_N - 1u);
                g_cog_st         = COG_ST_POINT;
            }
        }
        break;

    /* ---- 5. 反转结束停稳 → 进入算表 ---- */
    case COG_ST_STOP2:
        g_cog_tmr++;
        if (g_cog_tmr > (COG_TICK_HZ / 2u))     /* 0.5 s 停稳 */
        {
            g_cog_tmr = 0u;
            g_cog_st  = COG_ST_CALC;
        }
        break;

    /* ---- 6. 算表（正反相加去摩擦 → 缺 bin 圆周插值 → 去均值 → 轻度平滑 → 量化）---- */
    case COG_ST_CALC:
    {
        float    mean = 0.0f, friction = 0.0f;
        float    peak = 0.0f;
        float    lsb;
        uint16_t i;
        uint16_t nbad = 0u;

        /* ① 正反相加平均：I_cog = 0.5*(I_fwd + I_rev)，消摩擦、留齿槽、消对称相移 */
        for (i = 0u; i < COG_N; i++)
        {
            if ((Cog_BitGet(g_has_f, i) != 0u) && (g_cnt[i] >= COG_SAMP_MIN))
            {
                float mf = (float)g_mean_f[i] * COG_MEAN_LSB_A;
                float mr = g_acc[i] / (float)g_cnt[i];
                friction += 0.5f * (mf - mr); /* 正反向奇分量仅用于诊断 */
                g_acc[i] = 0.5f * (mf + mr);
                Cog_BitSet(g_has_f, i);         /* 复用位图标记"正反均有效" */
            }
            else
            {
                g_acc[i] = 0.0f;
                Cog_BitClear(g_has_f, i);
                nbad++;
            }
        }

        if (nbad > (COG_N / 8u))                /* 超过 12.5% 缺失 → 标定失败 */
        {
            g_cog_bad = (uint8_t)((nbad > 255u) ? 255u : nbad);
            g_cog_st  = COG_ST_FAIL;
            break;
        }

        /* ② 对偶发缺失的孤立 bin 做圆周线性插值补齐，避免表里出现 0 值尖坑 */
        if (nbad > 0u)
        {
            for (i = 0u; i < COG_N; i++)
            {
                if (Cog_BitGet(g_has_f, i) == 0u)
                {
                    uint16_t dl = 1u, dr = 1u;
                    uint16_t il, ir;
                    while ((dl < COG_N) && (Cog_BitGet(g_has_f, (uint16_t)((i + COG_N - dl) & (COG_N - 1u))) == 0u))
                    {
                        dl++;
                    }
                    while ((dr < COG_N) && (Cog_BitGet(g_has_f, (uint16_t)((i + dr) & (COG_N - 1u))) == 0u))
                    {
                        dr++;
                    }
                    il = (uint16_t)((i + COG_N - dl) & (COG_N - 1u));
                    ir = (uint16_t)((i + dr) & (COG_N - 1u));
                    g_acc[i] = (g_acc[il] * (float)dr + g_acc[ir] * (float)dl) / (float)(dl + dr);
                }
            }
        }

        /* ③ 全表去直流均值（纯零均值齿槽脉动） */
        for (i = 0u; i < COG_N; i++)
        {
            mean += g_acc[i];
        }
        mean *= (1.0f / (float)COG_N);
        for (i = 0u; i < COG_N; i++)
        {
            g_acc[i] -= mean;
        }

        /* ④ 轻度圆周 3 点平滑 [0.10, 0.80, 0.10]（1024 点下 168 次齿槽基波保留 90.3%，零相移） */
        {
            const float first = g_acc[0];
            float       prev  = g_acc[COG_N - 1u];
            for (i = 0u; i < COG_N; i++)
            {
                float cur  = g_acc[i];
                float next = ((i + 1u) < COG_N) ? g_acc[i + 1u] : first;
                float sm   = 0.10f * prev + 0.80f * cur + 0.10f * next;
                float av   = fabsf(sm);
                g_acc[i]   = sm;
                if (av > peak) { peak = av; }
                prev = cur;
            }
        }

        /* 峰值下限校验：低于 3 mA 说明电机未动或信号异常 */
        if (peak < COG_MIN_PEAK_A)
        {
            g_cog_bad = (uint8_t)((nbad > 255u) ? 255u : nbad);
            g_cog_st  = COG_ST_FAIL;
            break;
        }

        /* 算表期间中断仍可能触发停机。写入 RAM 表前再次核对反馈和运行态。 */
        if ((M0_Param.State != moto_Start) || !Enc_IsHealthy() || (g_enc.losses != g_cog_losses))
        {
            Cog_Abort();
            break;
        }
        /* ⑤ 自适应满幅量化成 int8_t（四舍五入，不截断） */
        lsb = peak / 120.0f;
        g_cog.magic    = COG_MAGIC;
        g_cog.n        = COG_N;
        g_cog.flags    = 1u;
        g_cog.lsb_a    = lsb;
        g_cog.amp_a    = peak;
        g_cog.reserved = 0u;
        g_cog_bad      = (uint8_t)((nbad > 255u) ? 255u : nbad);

        for (i = 0u; i < COG_N; i++)
        {
            float q = g_acc[i] / lsb;
            float r = (q >= 0.0f) ? (q + 0.5f) : (q - 0.5f);
            if (r >  127.0f) { r =  127.0f; }
            if (r < -127.0f) { r = -127.0f; }
            g_cog.tab[i] = (int8_t)r;
        }
        g_cog.sum = Cog_CheckSum(&g_cog);
        M0_Param.cog_friction_ua = (int32_t)(friction * (1e6f/(float)(COG_N-nbad)));
        M0_Param.cog_friction_valid = 1;

        /* 停机后发布保存请求，Calib_FlashWrite 会检查输出是否停止。 */
        Cog_CleanupAndStop();
        M0_Param.cog_en = 0u;   /* 标定成功也由用户显式开启 */
        g_cog_need_save = 1u;
        g_cog_st        = COG_ST_DONE;
        break;
    }

    default:
        break;
    }

    /* 失败也必须在本次轮询就清理，不能延到下一条命令之后。 */
    if (g_cog_st == COG_ST_FAIL) { Cog_CleanupAndStop(); }
    if (g_cog_st != COG_ST_IDLE) { VOFA_CogState = g_cog_st; }
    VOFA_CogBad = g_cog_bad;
    VOFA_CogAmp = g_cog.amp_a;
}
