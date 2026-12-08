#pragma once

#include "task_context.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace okef {

struct LoginFlow {
    // 1:1 port of LoginMixin masked phone row matcher (prefix3 + suffix4 same-row pairing + "最近" disambiguation)
    static std::optional<RectI> match_masked_phone_row(std::string_view phone,
                                                       std::string_view prev_phone,
                                                       const std::vector<OcrBoxLine>& ocr_lines,
                                                       int frame_h);

    static bool login_flow(TaskContext& ctx, std::string_view username, std::string_view previous_username = {});
    static bool relogin_same_account(TaskContext& ctx);
};

struct CombatRuntime {
    static std::array<std::string, 4> detect_team_portraits(TaskContext& ctx, const FrameBuffer& fb);
    static std::optional<int> detect_current_char_index(TaskContext& ctx, const FrameBuffer& fb);
    static double compute_sp_bar_progress_4k(const ImageView& fb) noexcept;

    static std::vector<std::string> generate_damage_rotation(const PakArchive& pak,
                                                             const std::array<std::string, 4>& team_zh);
    static std::vector<std::string> generate_auto_rotation(const PakArchive& pak,
                                                           const std::array<std::string, 4>& team_zh,
                                                           bool include_ult = true,
                                                           std::optional<int> active_slot_0based = std::nullopt);

    static int count_arena_cards(const ImageView& fb) noexcept;
    static bool is_arena_over_ten(const ImageView& fb) noexcept;
    static int select_dated_sequence_index(std::string_view start_ymd, std::string_view today_ymd, int seq_len) noexcept;
    static int calc_potion_use_count(bool is_hours_unit, int days_left, int deficit_runs) noexcept;

    static bool run_auto_battle_loop(TaskContext& ctx,
                                     YoloDetector& yolo,
                                     CombatScheduler& sched,
                                     const JsonVal& battle_cfg,
                                     bool in_protocol_space,
                                     const std::function<bool(const FrameBuffer&)>& extra_exit_check = {},
                                     double max_duration_s = 240.0);

    static void run_trigger_auto_combat_step(TaskContext& ctx,
                                             YoloDetector& yolo,
                                             CombatScheduler& sched,
                                             const JsonVal& battle_cfg);
};

struct CombatSuite {
    static bool try_dispatch(std::string_view class_name,
                             TaskContext& ctx,
                             YoloDetector& yolo,
                             CombatScheduler& sched,
                             const JsonVal& cfg,
                             bool& handled);

    static bool run_liaison_gift(TaskContext& ctx, const JsonVal& cfg);
    static bool run_battle_task(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                const JsonVal& cfg, bool is_daily);
    static bool run_war_echo(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                             const JsonVal& cfg, bool is_daily);
    static bool run_ying_tuo(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                             const JsonVal& cfg, bool is_daily);
    static bool run_demo_battle(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                const JsonVal& cfg);
    static bool run_baiqu_arena(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                const JsonVal& cfg);
    static bool run_auto_combat(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                const JsonVal& cfg);
};

} // namespace okef
