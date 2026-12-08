#pragma once

#include "combat_suite.h"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace okef {

struct WorldPoseState {
    bool valid{false};
    bool trusted{false};
    std::string map_id;
    double x{0.0};
    double y{0.0};
    double z{0.0};
    bool has_heading{false};
    double heading_deg{0.0};
    double heading_score{0.0};
    std::string source; // "capture" or "visual_map"
};

class WorldLocalizer {
public:
    void invalidate() noexcept;
    void set_transfer_anchor(std::string_view map_id, double x, double y, double z) noexcept;
    WorldPoseState sample_pose(TaskContext& ctx, std::string_view fallback_map_id = "map02");

private:
    bool has_anchor_{false};
    std::string anchor_map_id_{"map02"};
    double est_x_{0.0};
    double est_y_{0.0};
    double est_z_{0.0};
    FrameBuffer prev_minimap_patch_;
    int relogin_attempts_{0};
    std::chrono::steady_clock::time_point next_relogin_allowed_{};
};

struct ZipLineRunner {
    static bool try_board_and_ride_zipline(TaskContext& ctx, std::optional<double> target_bearing_deg = std::nullopt);
};

struct GridNavigationRunner {
    static double bearing_to_point_deg(double from_x, double from_z, double to_x, double to_z) noexcept;
    static double shortest_yaw_delta_deg(double current_deg, double target_deg) noexcept;
    static int compass_index_8(double dx, double dz) noexcept;
    static std::string_view compass_label_zh(int idx_0_to_7) noexcept;

    static bool navigate_grid_to(TaskContext& ctx,
                                 const GridNavPlanner& planner,
                                 WorldLocalizer& localizer,
                                 std::string_view map_id,
                                 double goal_x,
                                 double goal_z,
                                 double arrival_tol_m = 3.5);
};

class ItemNavigatorState {
public:
    void init(const PakArchive& pak, const std::filesystem::path& config_dir);
    void tick(TaskContext& ctx, WorldLocalizer& localizer, const JsonVal& cfg);

private:
    struct ItemPt {
        double x{0.0};
        double y{0.0};
        double z{0.0};
    };

    void load_marked_nolock();
    void save_marked_nolock();

    std::mutex mu_;
    bool initialized_{false};
    std::filesystem::path marked_path_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::vector<ItemPt>>> summary_db_;
    std::unordered_map<std::string, std::unordered_set<std::string>> marked_;
    std::string locked_hash_;
    std::string locked_map_;
    bool hold_active_{false};
    std::chrono::steady_clock::time_point hold_started_at_{};
};

struct WorldNavTasks {
    // Pure testable static helpers
    static bool parse_wuling_wan_ticket(std::string_view text, int& ceiling_tier_out) noexcept;
    static std::string_view wuling_ticket_template_for_tier(int tier) noexcept;
    static std::string normalize_observation_title(std::string_view text);
    static std::string match_observation_key(std::string_view raw_title);
    static std::optional<std::string> match_outpost_exchange_good(std::string_view ocr_name,
                                                                  std::span<const std::string_view> candidates);
    static std::string make_item_point_hash(std::string_view item_name, double x, double y, double z);
    static std::vector<std::string> build_item_overlay_lines(std::string_view item_name,
                                                             double dx,
                                                             double dz,
                                                             double dist_xz,
                                                             std::optional<double> dy_height);

    // Unified dispatcher for Regional Economy, Delegation, Farm, Photo & 3D World Navigation tasks
    static bool try_dispatch(std::string_view class_name,
                             TaskContext& ctx,
                             const GridNavPlanner& planner,
                             WorldLocalizer& localizer,
                             ItemNavigatorState& item_nav,
                             const JsonVal& cfg,
                             std::string_view account_id,
                             bool& handled);

    static bool run_regional_build(TaskContext& ctx, const JsonVal& cfg);
    static bool run_delivery_send(TaskContext& ctx, const JsonVal& cfg);
    static bool run_take_delivery(TaskContext& ctx, const JsonVal& cfg);
    static bool run_farm_related(TaskContext& ctx, const JsonVal& cfg);
    static bool run_environment_monitoring_photo(TaskContext& ctx,
                                                 const GridNavPlanner& planner,
                                                 WorldLocalizer& localizer,
                                                 const JsonVal& cfg);
    static bool run_delivery_task(TaskContext& ctx,
                                  const GridNavPlanner& planner,
                                  WorldLocalizer& localizer,
                                  const JsonVal& cfg,
                                  std::string_view account_id,
                                  bool is_daily);
};

} // namespace okef
