/* 只引入纯 C 头文件，不包含 STM32 HAL、寄存器桩或全局电机状态。 */
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include "moto_timing.h"
#include "moto_trajectory.h"
#include "foc_algo.h"

static void exercise(float dt_s, uint8_t smooth)
{
    MotoTrajectory a, b;
    unsigned int step;
    float previous_rpm = 0.0f;
    Trajectory_Reset(&a, 0.0f);
    Trajectory_Reset(&b, 100.0f);
    for (step = 0; step < 8000u; ++step) {
        float goal_deg = step < 100u ? 180.0f : -90.0f;
        enum TrajectoryResult result = Trajectory_Step(&a, goal_deg, 60.0f, 900.0f, dt_s, smooth);
        assert(result != TRAJ_INVALID);
        assert(fabsf(a.velocity_rpm - previous_rpm) <= 900.0f * dt_s + 0.0002f);
        assert(fabsf(a.velocity_rpm) <= 60.001f);
        previous_rpm = a.velocity_rpm;
        assert(Trajectory_Step(&b, 101.0f, 5.0f, 30.0f, dt_s, smooth) != TRAJ_INVALID);
    }
    assert(a.ref_deg == -90.0f && b.ref_deg == 101.0f);
    assert(a.velocity_rpm == 0.0f && b.velocity_rpm == 0.0f);
    Trajectory_Reset(&a, 12.0f);
    assert(Trajectory_Step(&a, 12.0f, 60, 900, dt_s, smooth) == TRAJ_DONE);
    assert(Trajectory_Step(&a, NAN, 60, 900, dt_s, smooth) == TRAJ_INVALID);
    assert(Trajectory_Step(&a, 0, INFINITY, 900, dt_s, smooth) == TRAJ_INVALID);
    assert(Trajectory_Step(&a, 0, 60, 0, dt_s, smooth) == TRAJ_INVALID);
    assert(Trajectory_Step(&a, 0, 60, 900, 0, smooth) == TRAJ_INVALID);
    assert(Trajectory_Step(&a, FLT_MAX, 60, 900, dt_s, smooth) == TRAJ_INVALID);
}

int main(void)
{
    assert(!isfinite(foc_wrap_pi(INFINITY)));
    assert(!isfinite(foc_wrap_2pi(-INFINITY)));
    assert(isnan(foc_wrap_pi(NAN)));
    assert(fabsf(foc_wrap_pi(FLT_MAX)) <= FOC_PI);
    assert(foc_wrap_2pi(-FLT_MAX) >= 0 && foc_wrap_2pi(-FLT_MAX) < FOC_2PI);
    assert(foc_wrap_2pi(-FLT_MIN) == 0.0f);
    assert(foc_wrap_pi(-FOC_PI) == -FOC_PI && foc_wrap_pi(FOC_PI) == FOC_PI);
    assert(SWEEP_SLOT_TICKS == MOTO_SPEED_HZ * 2u);
    assert(POS_TICKS_MS(500u) * 2u == MOTO_POSITION_HZ);
    exercise(MOTO_POSITION_DT_S, 0);
    exercise(MOTO_POSITION_DT_S, 1);
    printf("PASS C99 standalone trajectory and timing %u/%u/%u Hz\n",
           MOTO_CURRENT_HZ, MOTO_SPEED_HZ, MOTO_POSITION_HZ);
    return 0;
}
