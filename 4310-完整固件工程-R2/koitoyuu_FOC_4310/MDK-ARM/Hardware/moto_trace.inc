/*============================================================================
 * 文件    moto_trace.inc    电流单次阶跃捕获
 * 入口    Trace_OnControlTick()
 * 由 moto_current.c 包含。ADC 中断生产样本，冻结后主循环分页读取。
 * 每条记录含 8 个浮点数，最多保留 32 拍触发前样本。
 *
 * 函数索引
 *   Trace_OnControlTick()            在 PWM 更新后检查是否需要记录本拍
 *   Trace_Interrupted()              中止尚未完成的捕获
 *   Trace_Arm()                      取消旧记录并按需等待下一次目标阶跃
 *   Trace_Sample()                   识别目标变化并写入一行电流环快照
 *   Trace_Page()                     将冻结样本或实时状态填入 0x77 应答
 ============================================================================*/

#include "moto_trace.h"
#include <string.h>
static volatile uint8_t s_trace_state;
static volatile uint8_t s_pulse; /* 仅本次 ADC 捕获有效，绝不覆盖长期 Id_tgt */
static volatile uint32_t trace_gen, trace_count, trace_wr, trace_pre, trace_flags;
static volatile float trace_id, trace_iq, trace_bw, trace_kp, trace_ki;
static volatile float trace_buf[TRACE_LEN][8];

/***********************************************************
 * 函数名  Trace_Interrupted()
 * @brief  中止尚未完成的捕获
 * 输出    等待或采集状态改为 TRACE_ABORT，已就绪记录不变。
 ***********************************************************/
static void Trace_Interrupted(void)
{
    s_pulse = 0u;
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE)
        s_trace_state = TRACE_ABORT;
}

/***********************************************************
 * 函数名  Trace_Arm()
 * @brief  取消旧记录并按需等待下一次目标阶跃
 * @param  enable 为零时仅取消，非零时记录触发基线并等待。
 * 输出    更新记录代号并清空读写进度。运行条件不满足时中止。
 * @note   不启动电机，也不主动改变电流目标。
 ***********************************************************/
void Trace_Arm(uint8_t enable)
{
    s_pulse = 0u;
    s_trace_state = TRACE_IDLE;
    ++trace_gen;
    trace_count = trace_wr = trace_pre = 0u;
    if (!enable) return;
    trace_id = M0_Param.Id_tgt;
    trace_iq = M0_Param.Iq_tgt;
    s_trace_state = TRACE_ARMED;
    if (M0_Param.Mode != Current_Mode || M0_Param.State != moto_Start ||
        M0_Param.cur_ang_src != CUR_ANG_ENC) Trace_Interrupted();
}

/* 函数名 Trace_PulseBegin()   功能 在关中断的命令入口预置一次有限 Id 脉冲 */
uint8_t Trace_PulseBegin(void)
{
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE) return 0u;
    Trace_Arm(1u);
    s_pulse = (s_trace_state == TRACE_ARMED);
    return s_pulse;
}

/* 函数名 Trace_IdTarget()   功能 用捕获进度限定激励，32 拍预触发后输出 160 拍 */
static inline float Trace_IdTarget(void)
{
    if (s_pulse) {
        if (M0_Param.Id_tgt != 0.0f || M0_Param.Iq_tgt != 0.0f || M0_Param.cog_en ||
            M0_Param.vofa_grp != VOFA_GRP_CUR || M0_Param.Mode != Current_Mode ||
            M0_Param.State != moto_Start || M0_Param.cur_ang_src != CUR_ANG_ENC) {
            Trace_Interrupted();
        } else if (trace_count >= TRACE_PRE && trace_count < TRACE_LEN) {
            return 0.30f;
        }
    }
    return M0_Param.Id_tgt;
}

/***********************************************************
 * 函数名  Trace_Sample()
 * @brief  识别目标变化并写入一行电流环快照
 * @param  d、q 为实际应用的两轴电流参考，单位 A。
 * 输出    记录目标、参考、反馈和轴电压，达到 TRACE_LEN 后冻结。
 * @note   触发比较的是 Id_tgt、Iq_tgt，触发当拍同时保存开关与增益。
 ***********************************************************/
static void Trace_Sample(float d, float q)
{
    volatile float *row;
    if (M0_Param.Mode != Current_Mode || M0_Param.State != moto_Start ||
        M0_Param.cur_ang_src != CUR_ANG_ENC) { Trace_Interrupted(); return; }
    const float target = Trace_IdTarget();
    if (s_trace_state == TRACE_ABORT) return;
    if (s_trace_state == TRACE_ARMED &&
        (trace_id != target || trace_iq != M0_Param.Iq_tgt))
    {
        trace_pre = trace_count;
        trace_flags = M0_Param.cog_en | ((uint32_t)Moto_Current_GetDamping() << 1);
        trace_bw = M0_Param.cur_bw;
        trace_kp = M0_Param.cur_kp;
        trace_ki = M0_Param.cur_ki;
        s_trace_state = TRACE_ACTIVE;
    }
    row = trace_buf[trace_wr];
    row[0] = target; row[1] = M0_Param.Iq_tgt;
    row[2] = d; row[3] = q;
    row[4] = M0_Param.Id; row[5] = M0_Param.Iq;
    row[6] = M0_Param.Ud; row[7] = M0_Param.Uq;
    if (++trace_wr == TRACE_LEN) trace_wr = 0u;
    if (s_trace_state == TRACE_ARMED)
    {
        if (trace_count < TRACE_PRE) ++trace_count;
    }
    else if (++trace_count == TRACE_LEN) { s_pulse = 0u; s_trace_state = TRACE_READY; }
}

/***********************************************************
 * 函数名  Trace_Page()
 * @brief  将冻结样本或实时状态填入 0x77 应答
 * @param  page 为页号，w 指向调用方提供的应答字数组。
 * @return 成功返回 1，数据未冻结或样本页号越界返回 0。
 * @note   第 0 页为摘要，1～192 页为样本，第 193 页读取当前开关。
 ***********************************************************/
uint8_t Trace_Page(uint32_t page, uint32_t *w)
{
    uint32_t state = s_trace_state;
    w[3] = trace_gen;
    /* 第 193 页只读实时开关，即使第 0 页已冻结也不改变捕获状态。 */
    if (page == TRACE_LEN + 1u)
    {
        w[4] = state;
        w[7] = (uint32_t)Cur_Loop_Fre;
        w[8] = M0_Param.cog_en | ((uint32_t)Moto_Current_GetDamping() << 1);
        return 1u;
    }
    if (page == 0u)
    {
        uint32_t ready = state == TRACE_READY;
        float bw = ready ? trace_bw : M0_Param.cur_bw;
        float kp = ready ? trace_kp : M0_Param.cur_kp;
        float ki = ready ? trace_ki : M0_Param.cur_ki;
        w[4] = state;
        w[5] = ready ? TRACE_LEN : 0u;
        w[6] = ready ? trace_pre : 0u;
        w[7] = (uint32_t)Cur_Loop_Fre;
        w[8] = ready ? trace_flags :
            (M0_Param.cog_en | ((uint32_t)Moto_Current_GetDamping() << 1));
        memcpy(w+9,&bw,4); memcpy(w+10,&kp,4); memcpy(w+11,&ki,4);
        return 1u;
    }
    if (state != TRACE_READY || page > TRACE_LEN) return 0u;
    {
        uint32_t idx = (trace_wr + page - 1u) % TRACE_LEN, j;
        for (j=0; j<8; ++j) {
            float x = trace_buf[idx][j];
            memcpy(w+4+j,&x,4);
        }
    }
    return 1u;
}

/***********************************************************
 * 函数名  Trace_OnControlTick()
 * @brief  在 PWM 更新后检查是否需要记录本拍
 * @param  id_ref、iq_ref 为本拍送入 PI 的参考，单位 A。
 * 输出    只在等待触发或采集中调用 Trace_Sample。
 ***********************************************************/
static inline void Trace_OnControlTick(float id_ref, float iq_ref)
{
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE)
        Trace_Sample(id_ref, iq_ref);
}
