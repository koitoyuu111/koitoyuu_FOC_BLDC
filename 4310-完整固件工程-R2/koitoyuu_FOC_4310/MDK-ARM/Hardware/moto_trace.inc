/* 仅由电流环包含。单次捕获静态占用 6 KiB，主循环改索引前先置空闲。
 * ADC 中断可以抢占主循环，记录就绪后冻结环形缓冲，供分包读取。 */
#include "moto_trace.h"
#include <string.h>
static volatile uint8_t s_trace_state;
static volatile uint32_t trace_gen, trace_count, trace_wr, trace_pre, trace_flags;
static volatile float trace_id, trace_iq, trace_bw, trace_kp, trace_ki;
static volatile float trace_buf[TRACE_LEN][8];

static void Trace_Interrupted(void)
{
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE)
        s_trace_state = TRACE_ABORT;
}

void Trace_Arm(uint8_t enable)
{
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

static void Trace_Sample(float d, float q)
{
    volatile float *row;
    if (M0_Param.Mode != Current_Mode || M0_Param.State != moto_Start ||
        M0_Param.cur_ang_src != CUR_ANG_ENC) { Trace_Interrupted(); return; }
    if (s_trace_state == TRACE_ARMED &&
        (trace_id != M0_Param.Id_tgt || trace_iq != M0_Param.Iq_tgt))
    {
        trace_pre = trace_count;
        trace_flags = M0_Param.cog_en | ((uint32_t)Moto_Current_GetDamping() << 1);
        trace_bw = M0_Param.cur_bw;
        trace_kp = M0_Param.cur_kp;
        trace_ki = M0_Param.cur_ki;
        s_trace_state = TRACE_ACTIVE;
    }
    row = trace_buf[trace_wr];
    row[0] = M0_Param.Id_tgt; row[1] = M0_Param.Iq_tgt;
    row[2] = d; row[3] = q;
    row[4] = M0_Param.Id; row[5] = M0_Param.Iq;
    row[6] = M0_Param.Ud; row[7] = M0_Param.Uq;
    if (++trace_wr == TRACE_LEN) trace_wr = 0u;
    if (s_trace_state == TRACE_ARMED)
    {
        if (trace_count < TRACE_PRE) ++trace_count;
    }
    else if (++trace_count == TRACE_LEN) s_trace_state = TRACE_READY;
}

/* 第 0 页报告捕获状态，数据页返回冻结序列中的原始浮点位模式。 */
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

/* 未触发和已冻结时都不改写缓冲。由电流环调用，每拍最多写入一个样本。 */
static inline void Trace_OnControlTick(float id_ref, float iq_ref)
{
    if (s_trace_state == TRACE_ARMED || s_trace_state == TRACE_ACTIVE)
        Trace_Sample(id_ref, iq_ref);
}
