/* ============================================================================
 *  电角度零点标定 + 一键全自动标定
 *
 *  电角度零点：开环正反各转一趟，分别记录"命令角 − 编码器角"的差，取平均当 theta_off。
 *  一键标定：非阻塞状态机（Calib_AutoPoll），主循环里推进，把上面几步串起来。
 *
 *  Flash 存取在 calib_flash.c，齿槽标定在 calib_cog.c。
 * ==========================================================================*/

#include "Calib.h"
#include "Moto.h"
#include "Moto_Task.h"
#include "vofa.h"
#include <stddef.h>
#include <math.h>


/* 五、一键全自动标定（非阻塞状态机，主循环里推进） */

typedef enum
{
    CALA_IDLE = 0,
    CALA_STOP1,         /* ① 停机等停稳                         */
    CALA_ALIGN_F,       /* ② 正转前的对齐                       */
    CALA_SPIN_F,        /* ③ 正向旋转：判方向 + 累计角度差        */
    CALA_STOP2,         /* ④ 停机等停稳（要反向，先停住）         */
    CALA_ALIGN_R,       /* ⑤ 反转前的对齐（从静止反向起步最稳）   */
    CALA_SPIN_R,        /* ⑥ 反向旋转：再累计一次 */
    CALA_STOP3,         /* ⑦ 停机                                */
    CALA_SAVE,          /* ⑧ 两次取平均 + 存 Flash                */
    CALA_DONE,          /* ✔ 成功                                */
    CALA_FAIL           /* ✘ 失败                                */
} CalAutoState;

#define CALA_T_STOP_MS      (300u)
#define CALA_T_SPIN_MS      (1500u)
#define CALA_T_SPIN_MAX_MS  (8000u)
#define CALA_SPIN_RPM       (100.0f)

static volatile CalAutoState g_cala = CALA_IDLE;
static uint32_t s_cal_losses;
static float s_previous_dir, s_previous_offset;
static uint8_t s_previous_lock;
static uint32_t     g_cala_t0   = 0u;
static uint8_t      g_cala_why  = 0u;       /* 失败原因码，见 Calib.h */
static uint32_t     g_spin_run_t0 = 0u;     /* 升到 RUN 的时刻（正/反转共用） */


/* 电角度零点两次测量的结果（正转 / 反转各一次，最后取平均） */
static float    s_off[2]    = {0.0f, 0.0f};
static uint8_t  s_off_ok[2] = {0u, 0u};



/*==============================================================================
 * 四、测量
 *============================================================================*/

/***********************************************************
* @brief   电角度零点标定 —— 运行中累加（每个控制周期调）
* 为什么不能靠 ALIGN 静止对齐、为什么必须转起来 —— 见 Calib.h
***********************************************************/
static volatile float    s_th_sin_sum = 0.0f;   /* 圆周均值 sin 累加（防 ±π 边界跳变） */
static volatile float    s_th_cos_sum = 0.0f;   /* 圆周均值 cos 累加 */
static volatile uint32_t s_th_n       = 0u;     /* 累加了多少点 */

void Calib_ThetaReset(void)
{
    s_th_sin_sum = 0.0f;
    s_th_cos_sum = 0.0f;
    s_th_n       = 0u;
}


void Calib_ThetaAccum(void)
{
    float th_enc;
    float diff;

    /* 只在"开环匀速跑起来"的时候累加：
     * · 升频阶段（ALIGN/RAMP）转速在变，不采
     * · 转速太低（电频率 < 5Hz）齿槽占比大，不采
     * · 编码器关着就没得采 */
    if ((M0_Param.ol_stage != OL_RUN) || (g_enc.en == 0u))
    {
        return;
    }
    if (fabsf(M0_Param.ol_w) < (_2PI * 5.0f))
    {
        return;
    }

    /* 编码器 → 电角度（还没加零点修正）*/
    th_enc = ((float)g_enc.raw / ENC_RES_F) * M0_Param.Pole * _2PI;
    th_enc *= M0_Param.enc_dir;

    /* 单位向量累加（sin/cos 圆周均值）：在 ±π 边界处绝无算术平均跳变 */
    diff = M0_Param.ol_theta - th_enc;
    diff = foc_wrap_pi(diff);

    s_th_sin_sum += _mysin(diff);
    s_th_cos_sum += _mycos(diff);
    s_th_n++;
}



uint8_t Calib_ThetaFinalize(void)
{
    uint32_t n;
    float    s_sum, c_sum, off;

    /* 取快照，减少主循环与 ISR 并发读取窗口 */
    n     = s_th_n;
    s_sum = s_th_sin_sum;
    c_sum = s_th_cos_sum;

    if (n < 200u)                       /* 点太少（不到 10ms）不用 */
    {
        return 0u;
    }

    off = atan2f(s_sum, c_sum);         /* 圆周均值：全圆无奇点 */

    /* 卷绕到 [0, 2π) —— 极对数是整数，所以它只在这个区间内唯一 */
    off = foc_wrap_2pi(off);

    M0_Param.theta_off = off;
    return 1u;
}


void Calib_ThetaPairReset(void)
{
    s_off[0] = s_off[1] = 0.0f;
    s_off_ok[0] = s_off_ok[1] = 0u;
}


/***********************************************************
* @brief  把当前累计结果收成一次 theta_off，并记到第 half 趟里
* @param  half  0 = 正转那趟，1 = 反转那趟
* @return 1 = 点数够，0 = 点数不够（这趟白转了）
***********************************************************/
uint8_t Calib_ThetaFinalizeTo(uint8_t half)
{
    if (Calib_ThetaFinalize() == 0u)
    {
        return 0u;
    }

    s_off[half & 1u]    = M0_Param.theta_off;
    s_off_ok[half & 1u] = 1u;
    return 1u;
}


/* @brief 两趟都收好了 → 取平均，写进 M0_Param.theta_off */
uint8_t Calib_ThetaPairFinish(void)
{
    float d;
    float off;

    if ((s_off_ok[0] == 0u) || (s_off_ok[1] == 0u))
    {
        return 0u;
    }

    d = s_off[1] - s_off[0];
    d = foc_wrap_pi(d);

    off = s_off[0] + (0.5f * d);

    off = foc_wrap_2pi(off);

    M0_Param.theta_off = off;
    return 1u;
}



/* @brief 编码器方向自检 —— 运行时反复调用，自动收敛 */
void Calib_EncDirCheck(void)
{
    static uint8_t vote_n = 0u;
    static int8_t  vote   = 0;

    int32_t d     = (int32_t)g_enc.delta;    /* 本窗口编码器增量（已处理过零）*/
    float   w_cmd = M0_Param.w;                     /* 指令电角速度 rad/s */

    /* 手动锁定优先。 */
    if (g_enc_dir_lock != 0u)
    {
        return;
    }

    /* 静止 / 增量太小的时候不判 —— 两个都是 0 或接近 0，比不出方向。
     * （这里刻意不用 abs()：C 库里 int 版的 abs 要先 include <stdlib.h>，
     * 而嵌入式里手写比较更省事也更明确。）*/
    /*增量门限按分辨率放大 128 倍（14 位 10 码 ≈ 21 位 1280 码 ≈ 0.22°）。
     * 不改的话 21 位下 10 码只有 0.0017°，静止噪声就能过门限 → 转向投票乱跳。 */
    if ((fabsf(w_cmd) < (_2PI * 2.0f)) || ((d < 1280) && (d > -1280)))
    {
        vote_n = 0u;
        vote   = 0;
        return;
    }

    vote += (((d > 0) == (w_cmd > 0.0f)) ? 1 : -1);

    if (++vote_n >= 5u)
    {
        M0_Param.enc_dir = (vote >= 0) ? (+1.0f) : (-1.0f);
        vote_n = 0u;
        vote   = 0;
    }
}



/* @brief 标定状态摘要：1 = 方向和零点都像样了 */
uint8_t Calib_IsReady(void)
{
    if ((M0_Param.enc_dir != 1.0f) && (M0_Param.enc_dir != -1.0f))
    {
        return 0u;
    }
    if ((M0_Param.theta_off < 0.0f) || (M0_Param.theta_off >= _2PI))
    {
        return 0u;
    }
    return 1u;
}



/* 每步的"等够了没" */
static uint8_t Cala_Elapsed(uint32_t ms)
{
    return ((HAL_GetTick() - g_cala_t0) >= ms) ? 1u : 0u;
}


static void Cala_Goto(CalAutoState s)
{
    g_cala       = s;
    g_cala_t0    = HAL_GetTick();
    g_spin_run_t0 = 0u;                     /* 换步就重新等"进入 RUN" */

    /* 顺带把进度写到上位机那个结果变量上（VOFA 校准组 ch6/ch7 就是它）：
     * 10+n = 正在自动标定，第 n 步        1 = 成功        2 = 失败
     * 借用 vofa.h 的变量而不是自己再开一个 —— 上位机只认这一个。 */
    if ((s >= CALA_STOP1) && (s <= CALA_SAVE))
    {
        VOFA_CalibResult = (uint8_t)(10u + (uint8_t)s);
    }
    else if (s == CALA_DONE)
    {
        /* 标定过程中把 ol_f_e_hz 改过（对齐时给 0.5Hz、判方向时给 ±100rpm 当量），
         * 结束必须恢复默认 —— 否则用户之后启动时"目标转速"还是标定残留值，
         * 表现就是"启动了但几乎不转/转得很怪"。（踩过） */
        M0_Param.ol_f_e_hz = OL_ElecFreq_Hz;
        VOFA_CalibResult   = 1u;
    }
    else if (s == CALA_FAIL)
    {
        Moto_Set_State(moto_Stop);
        g_enc_dir_lock = s_previous_lock;
        M0_Param.enc_dir = s_previous_dir;
        M0_Param.theta_off = s_previous_offset;
        M0_Param.ol_f_e_hz = OL_ElecFreq_Hz;    /* 失败/中止同样要恢复 */
        VOFA_CalibResult   = (g_cala_why != 0u) ? g_cala_why : CAL_FAIL_UNKNOWN;
    }
}



void Calib_AutoStart(void)
{
    if ((g_cala != CALA_IDLE) && (g_cala != CALA_DONE) && (g_cala != CALA_FAIL))
    {
        return;                             /* 已经在跑了，别重入 */
    }
    if (Cog_AutoBusy() != 0u)
    {
        return;                             /* 齿槽标定在跑：两个状态机抢电机 = 都完蛋 */
    }
    s_cal_losses = g_enc.losses;
    s_previous_lock = g_enc_dir_lock;
    g_enc_dir_lock = 0u;
    s_previous_dir = M0_Param.enc_dir;
    s_previous_offset = M0_Param.theta_off;
    Calib_ThetaReset();                     /* 清空累加器，别混进上一次的数据 */
    Calib_ThetaPairReset();                 /* 正/反两趟的结果也清掉 */
    Cala_Goto(CALA_STOP1);
}



void Calib_AutoAbort(void)
{
    if ((g_cala != CALA_IDLE) && (g_cala != CALA_DONE) && (g_cala != CALA_FAIL))
    {
        (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
        g_cala_why  = CAL_FAIL_ABORT;       /* 被停止/急停命令打断 */
        Cala_Goto(CALA_FAIL);
    }
}



uint8_t Calib_AutoBusy(void)
{
    if ((g_cala == CALA_IDLE) || (g_cala == CALA_DONE) || (g_cala == CALA_FAIL))
    {
        return 0u;
    }
    return 1u;
}



/***********************************************************
* @brief  起一趟旋转（正/反共用）：复位开环 → 进 ALIGN → 给目标转速
* @param  rpm  目标转速，正 = 正转，负 = 反转
***********************************************************/
static void Cala_StartSpin(float rpm)
{
    Moto_Set_Mode(Openloop_Mode);
    Moto_OpenLoop_Reset();                  /* 进 ALIGN，角度归 0 */

    /* ⚠ 目标频率要在这里就设成 slew 的终点：
     * 阶段机是"按斜率爬向 ol_f_e_hz"的，ALIGN 期间 ol_w 恒为 0，
     * 一进 RAMP 就开始朝它爬 —— 正好。 */
    M0_Param.ol_f_e_hz = rpm * M0_Param.Pole / 60.0f;
    Moto_Set_State(moto_Start);
}



/***********************************************************
* @brief  旋转段公共推进：等进 RUN → 再跑 CALA_T_SPIN_MS → 返回 1（该收尾了）
* 每拍都把目标频率写一遍（值一样，无害）—— 顺便挡住中途被人改掉。
***********************************************************/
static uint8_t Cala_SpinPoll(float rpm)
{
    M0_Param.ol_f_e_hz = rpm * M0_Param.Pole / 60.0f;

    if (M0_Param.ol_stage == OL_RUN)
    {
        /* 稳定时长必须从【进入 RUN 那一刻】开始算！
         * 以前是从进入 SPIN 算的，但升频本身就要 2.8s（对齐 0.5s +
         * 23.3Hz/10Hz每秒），等 ol_stage 到 RUN 时早就超过阈值了
         * → 立刻跳走 → Calib_ThetaAccum 一个点都没累到
         * → Finalize 点数不足 → 报"校准失败"。（踩过） */
        if (g_spin_run_t0 == 0u)
        {
            g_spin_run_t0 = HAL_GetTick();
        }
        if ((HAL_GetTick() - g_spin_run_t0) >= CALA_T_SPIN_MS)
        {
            return 1u;
        }
    }
    else
    {
        g_spin_run_t0 = 0u;                 /* 还没进 RUN（或在 ALIGN/RAMP），不计时 */
    }

    /* 总超时兜底：升频一直上不去就别卡死
     *（这种情况 Finalize 会因点数不足而失败，失败码 21 能区分出来）*/
    if (Cala_Elapsed(CALA_T_SPIN_MAX_MS) != 0u)
    {
        return 1u;
    }

    return 0u;
}



void Calib_AutoPoll(void)
{
    /* 即使两次轮询之间已经重新同步，标定过程中丢过反馈也要作废。 */
    if (Calib_AutoBusy() && (!Enc_IsHealthy() || g_enc.losses != s_cal_losses ||
        !Moto_CurrentOffsetReady() || Vofa_ProtoStopPending()))
    {
        Calib_AutoAbort();
        return;
    }
    switch (g_cala)
    {
        /* ① 停机等停稳 ---------- */
        case CALA_STOP1:
            (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
            if (Cala_Elapsed(CALA_T_STOP_MS) != 0u)
            {
                Cala_Goto(CALA_ALIGN_F);
            }
            break;

        /* ② 正转前的对齐 ---------- */
        case CALA_ALIGN_F:
            Cala_StartSpin(+CALA_SPIN_RPM);
            Cala_Goto(CALA_SPIN_F);
            break;

        /* ③ 正向旋转 ---------- */
        case CALA_SPIN_F:
            if (Cala_SpinPoll(+CALA_SPIN_RPM) != 0u)
            {
                /* 这一趟收成一次 theta_off（含 δ）*/
                Moto_Set_State(moto_Stop);
                if (Calib_ThetaFinalizeTo(0u) == 0u)
                {
                    g_cala_why  = CAL_FAIL_FEWPTS;      /* 转起来的时间不够 / 转速太低 */
                    Cala_Goto(CALA_FAIL);
                    break;
                }
                Calib_ThetaReset();                     /* 清空，给反转那趟用 */
                Cala_Goto(CALA_STOP2);
            }
            break;

        /* ④ 停机等停稳（要反向，必须先停住）---------- */
        case CALA_STOP2:
            (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
            if (Cala_Elapsed(CALA_T_STOP_MS) != 0u)
            {
                Cala_Goto(CALA_ALIGN_R);
            }
            break;

        /* ⑤ 反转前的对齐 ---------- */
        case CALA_ALIGN_R:
            Cala_StartSpin(-CALA_SPIN_RPM);             /* 负 = 反转 */
            Cala_Goto(CALA_SPIN_R);
            break;

        /* ⑥ 反向旋转 ---------- */
        case CALA_SPIN_R:
            if (Cala_SpinPoll(-CALA_SPIN_RPM) != 0u)
            {
                Moto_Set_State(moto_Stop);
                if (Calib_ThetaFinalizeTo(1u) == 0u)
                {
                    g_cala_why  = CAL_FAIL_FEWPTS;
                    Cala_Goto(CALA_FAIL);
                    break;
                }
                Cala_Goto(CALA_STOP3);
            }
            break;

        /* ⑦ 停机 ---------- */
        case CALA_STOP3:
            (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
            if (Cala_Elapsed(CALA_T_STOP_MS) != 0u)
            {
                Cala_Goto(CALA_SAVE);
            }
            break;

        /* ⑧ 两次取平均 + 存 Flash ---------- */
        case CALA_SAVE:
            /* 进来先把电机停掉，等 CCR 真的清零、转子停住，再写 Flash
             * （擦页 20~30ms 期间 ISR 进不来，电机不能带着转）*/
            if (M0_Param.State != moto_Stop)
            {
                (g_stop_reason = (g_stop_reason ? g_stop_reason : 5u), Moto_Set_State(moto_Stop));
                g_cala_t0 = HAL_GetTick();          /* 重新计时 */
                break;
            }
            if (Cala_Elapsed(CALA_T_STOP_MS) != 0u)
            {
                /* 正/反两趟的 theta_off 取平均 —— δ 抵消，剩下真零点 */
                if (Calib_ThetaPairFinish() == 0u)
                {
                    g_cala_why  = CAL_FAIL_FEWPTS;  /* 有一趟没攒够点 */
                    Cala_Goto(CALA_FAIL);
                }
                else if (Calib_IsReady() == 0u)
                {
                    g_cala_why  = CAL_FAIL_BADDATA;
                    Cala_Goto(CALA_FAIL);
                }
                else if (Calib_Save() != 0u)
                {
                    M0_Param.calib_ok = 1u;
                    Cala_Goto(CALA_DONE);
                }
                else
                {
                    g_cala_why  = CAL_FAIL_FLASH;
                    Cala_Goto(CALA_FAIL);
                }
            }
            break;

        case CALA_DONE:
        case CALA_FAIL:
        case CALA_IDLE:
        default:
            /* 终态：保持标志给上位机看，不做事 */
            break;
    }
}
