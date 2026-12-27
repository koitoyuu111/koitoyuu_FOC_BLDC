#ifndef MOTO_TRAJECTORY_H
#define MOTO_TRAJECTORY_H

/* 与板卡、编码器和中断无关的单轴轨迹规划器。C99，每轴持有一份状态。
 * 输入为连续机械角（度）、机械转速（RPM）、加速度上限（RPM/s）和固定周期（秒）。
 * 调用方负责跨圈、目标行程校验及停机。返回错误后必须重新初始化再运行。 */
#include <math.h>
#include <stdint.h>

#define TRAJ_FILTER_TAPS 32u
enum TrajectoryResult { TRAJ_INVALID = -1, TRAJ_MOVING = 0, TRAJ_DONE = 1 };

typedef struct {
    float path_deg;            /* 梯形规划的内部位置，用它判断离目标还有多远 */
    float ref_deg;             /* 平滑后的给定，实际送位置 P */
    float path_residue_deg;    /* 积分舍入余量，换向或中途换目标时不能清零 */
    float ref_residue_deg;
    float raw_rpm;             /* 未平滑的有符号速度，限加速度以上一拍为基准 */
    float velocity_rpm;
    float accel_rpm_s;
    float mean_rpm;
    float history_rpm[TRAJ_FILTER_TAPS];
    uint8_t write_index;       /* 下一拍将覆盖的位置 */
    uint8_t used;              /* 启动时未写过的位置视作零，无需每次使能都清数组 */
    uint8_t tail_ticks;        /* 距最后一次非零输入移出窗口还剩几拍 */
} MotoTrajectory;

static inline void Trajectory_Reset(MotoTrajectory *axis, float start_deg)
{
    axis->path_deg = axis->ref_deg = start_deg;
    axis->path_residue_deg = axis->ref_residue_deg = 0.0f;
    axis->raw_rpm = axis->velocity_rpm = axis->accel_rpm_s = 0.0f;
    axis->mean_rpm = 0.0f;
    axis->write_index = axis->used = axis->tail_ticks = 0u;
}

/* 32 点等权 FIR。每次只处理进出窗口的两个值，开销不随历史长度增加。
 * 分母始终为 32，首拍从静止起步。1 kHz 时群延迟 15.5 ms。 */
static inline float Trajectory_SmoothRpm(MotoTrajectory *axis, float input_rpm)
{
    float old_rpm = 0.0f;
    if (axis->used == TRAJ_FILTER_TAPS) {
        old_rpm = axis->history_rpm[axis->write_index];
    } else {
        ++axis->used;
    }
    axis->history_rpm[axis->write_index] = input_rpm;
    axis->write_index = (axis->write_index + 1u) % TRAJ_FILTER_TAPS;
    axis->mean_rpm += (input_rpm - old_rpm) / (float)TRAJ_FILTER_TAPS;
    if (input_rpm != 0.0f) axis->tail_ticks = TRAJ_FILTER_TAPS;
    else if (axis->tail_ticks) --axis->tail_ticks;
    if (!axis->tail_ticks) axis->mean_rpm = 0.0f;
    return axis->mean_rpm;
}

/* 例如多圈远离零点后，小于单精度分辨率的单拍位移会被舍掉。
 * 记录本拍未累加进去的差额，下次补回。两个积分器各用一份余量。 */
static inline void Trajectory_Advance(float *position_deg, float *residue_deg, float step_deg)
{
    float delta_deg = step_deg + *residue_deg;
    float next_deg = *position_deg + delta_deg;
    *residue_deg = delta_deg - (next_deg - *position_deg);
    *position_deg = next_deg;
}

/* 运行中允许改变目标，平滑开关须停机改变并复位。完成仅代表轨迹已到终点，
 * 实际到位还要检查反馈误差与速度。调用方传入已分配、已复位的 axis。 */
static inline enum TrajectoryResult Trajectory_Step(MotoTrajectory *axis, float goal_deg,
        float max_rpm, float max_accel_rpm_s, float dt_s, uint8_t smooth)
{
    const float deg_per_rpm = 6.0f * dt_s;  /* 1 RPM = 360° / 60 s */
    const float delta_rpm = max_accel_rpm_s * dt_s;
    const float remaining_deg = (goal_deg - axis->path_deg) - axis->path_residue_deg;
    float distance_ticks_rpm, brake_steps, desired_rpm, next_rpm;
    uint32_t steps;

    if (!(max_rpm > 0.0f && isfinite(max_rpm) && deg_per_rpm > 0.0f &&
          isfinite(deg_per_rpm) && delta_rpm > 0.0f && isfinite(delta_rpm) &&
          isfinite(remaining_deg) && isfinite(axis->raw_rpm))) return TRAJ_INVALID;

    /* 以 RPM·拍表述剩余距离。匀减速离散和为 n*v - n*(n-1)*Δv/2。
     * 先反求拍数，再按实际剩余距离分配首拍速度。转换整数前检查上界。 */
    distance_ticks_rpm = fabsf(remaining_deg) / deg_per_rpm;
    brake_steps = sqrtf(0.25f + 2.0f * distance_ticks_rpm / delta_rpm) + 0.5f;
    if (!(brake_steps >= 0.0f && brake_steps < 4294967296.0f)) return TRAJ_INVALID;
    steps = (uint32_t)brake_steps;
    desired_rpm = steps ? distance_ticks_rpm / (float)steps +
                          0.5f * (float)(steps - 1u) * delta_rpm : 0.0f;
    if (desired_rpm > max_rpm) desired_rpm = max_rpm;
    if (remaining_deg < 0.0f) desired_rpm = -desired_rpm;

    /* 限制有符号速度增量。若新目标在身后，先制动再反向。 */
    next_rpm = desired_rpm;
    if (next_rpm < axis->raw_rpm - delta_rpm) next_rpm = axis->raw_rpm - delta_rpm;
    if (next_rpm > axis->raw_rpm + delta_rpm) next_rpm = axis->raw_rpm + delta_rpm;
    if (fabsf(remaining_deg - next_rpm * deg_per_rpm) < 0.00001f &&
        fabsf(next_rpm) <= delta_rpm + 0.0001f) {
        axis->path_deg = goal_deg;
        axis->path_residue_deg = 0.0f;
    } else {
        Trajectory_Advance(&axis->path_deg, &axis->path_residue_deg, next_rpm * deg_per_rpm);
    }

    axis->raw_rpm = next_rpm;
    if (smooth) next_rpm = Trajectory_SmoothRpm(axis, next_rpm);
    axis->accel_rpm_s = (next_rpm - axis->velocity_rpm) / dt_s;
    axis->velocity_rpm = next_rpm;
    Trajectory_Advance(&axis->ref_deg, &axis->ref_residue_deg, next_rpm * deg_per_rpm);
    if (!isfinite(axis->ref_deg) || !isfinite(axis->accel_rpm_s) ||
        !isfinite(axis->path_deg)) return TRAJ_INVALID;
    if (!axis->tail_ticks && axis->raw_rpm == 0.0f && axis->path_deg == goal_deg) {
        axis->ref_residue_deg = 0.0f;
        axis->ref_deg = goal_deg;
        return TRAJ_DONE;
    }
    return TRAJ_MOVING;
}
#endif
