#pragma once

#include "task_context.h"

#include <string_view>

namespace okef {

struct Batch1Tasks {
    // Dispatches any Batch-1 user-facing task; sets `handled = true` if `class_name` belongs to Batch 1.
    static bool try_dispatch(std::string_view class_name, TaskContext& ctx, const JsonVal& cfg, bool& handled);

    // Real-time background world triggers
    static bool run_trigger_auto_pick(TaskContext& ctx, const JsonVal& cfg);
    static bool run_trigger_auto_interaction(TaskContext& ctx, const JsonVal& cfg);

    // Batch-1 Pure-UI, Dijiang & Utility One-Time Tasks
    static bool run_test_start_game(TaskContext& ctx, const JsonVal& cfg);
    static bool run_home_point(TaskContext& ctx, const JsonVal& cfg);
    static bool run_mail(TaskContext& ctx, const JsonVal& cfg);
    static bool run_craft_weapon(TaskContext& ctx, const JsonVal& cfg);
    static bool run_daily_reward(TaskContext& ctx, const JsonVal& cfg);
    static bool run_activity_reward(TaskContext& ctx, const JsonVal& cfg);
    static bool run_boat_organize(TaskContext& ctx, const JsonVal& cfg);
    static bool run_boat_harvest(TaskContext& ctx, const JsonVal& cfg);
    static bool run_credit_collect(TaskContext& ctx, const JsonVal& cfg);
    static bool run_credit_shop(TaskContext& ctx, const JsonVal& cfg);
    static bool run_matrix_clean(TaskContext& ctx, const JsonVal& cfg);
    static bool run_warehouse_transfer(TaskContext& ctx, const JsonVal& cfg);
    static bool run_demo_draw(TaskContext& ctx, const JsonVal& cfg);
};

} // namespace okef
