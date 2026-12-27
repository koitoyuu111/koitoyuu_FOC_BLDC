/*============================================================================
 * 文件    moto_trajectory.h    单轴离散轨迹计算
 * 入口    Trajectory_Step()
 * 每轴独立持有 MotoTrajectory 状态，首次使用前复位。
 * 仅依赖标准数学与整数类型，不读写板级寄存器。
 *
 * 函数索引
 *   Trajectory_Reset()               把一条轨迹复位到给定起点
 *   Trajectory_SmoothRpm()           对速度做 32 点等权滑动平均
 *   Trajectory_Advance()             补回逐拍积分时损失的浮点位移
 *   Trajectory_Step()                按制动距离与加速度限制推进一拍轨迹
 ============================================================================*/

#ifndef MOTO_TRAJECTORY_H
#define MOTO_TRAJECTORY_H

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

/***********************************************************
 * 函数名  Trajectory_Reset()
 * @brief  把一条轨迹复位到给定起点
 * @param  axis 指向本轴状态，start_deg 为初始连续角，单位度。
 * 输出    清零速度、加速度、舍入余量和滤波计数。
 * @note   未写过的历史按零处理，不需要逐项清空数组。
 ***********************************************************/
static inline void Trajectory_Reset(MotoTrajectory *axis, float start_deg)
{
    axis->path_deg = axis->ref_deg = start_deg;
    axis->path_residue_deg = axis->ref_residue_deg = 0.0f;
    axis->raw_rpm = axis->velocity_rpm = axis->accel_rpm_s = 0.0f;
    axis->mean_rpm = 0.0f;
    axis->write_index = axis->used = axis->tail_ticks = 0u;
}

/***********************************************************
 * 函数名  Trajectory_SmoothRpm()
 * @brief  对速度做 32 点等权滑动平均
 * @param  axis 提供环形历史，input_rpm 为未平滑的速度。
 * @return 返回平滑速度，单位 RPM，维护窗口索引与尾拍计数。
 * @note   每拍只更新一个样本。默认 1 kHz 时群延迟为 15.5 ms。
 ***********************************************************/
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

/***********************************************************
 * 函数名  Trajectory_Advance()
 * @brief  补回逐拍积分时损失的浮点位移
 * @param  position_deg 与 residue_deg 指向位置和上次余量，step_deg 是本拍位移。
 * 输出    原地更新连续角和新余量，单位均为度。
 * @note   原始路径与平滑路径各有独立余量，运行中改目标时保留。
 ***********************************************************/
static inline void Trajectory_Advance(float *position_deg, float *residue_deg, float step_deg)
{
    float delta_deg = step_deg + *residue_deg;
    float next_deg = *position_deg + delta_deg;
    *residue_deg = delta_deg - (next_deg - *position_deg);
    *position_deg = next_deg;
}

/***********************************************************
 * 函数名  Trajectory_Step()
 * @brief  按制动距离与加速度限制推进一拍轨迹
 * @param  axis 为已复位状态，goal_deg 为连续目标。max_rpm、max_accel_rpm_s 是速度与加速度上限。
 * @return TRAJ_MOVING 仍在规划，TRAJ_DONE 轨迹已结束，TRAJ_INVALID 须停机复位。
 * @note   dt_s 为固定周期，smooth 为平滑开关。轨迹结束不等于转子已经到位。
 ***********************************************************/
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
