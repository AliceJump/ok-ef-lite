#pragma once

#include "../core/config_store.h"
#include "../core/pak_archive.h"
#include "../core/rotation_ast.h"
#include "../infer/ai_perception.h"
#include "../platform/win32_device.h"
#include "../vision/vision_avx2.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace okef {

class WorldLocalizer;
class ItemNavigatorState;

struct WorldPoint2D {
    double x{0.0};
    double z{0.0};
    bool via_zipline{false};
    bool narrow_stop{false};
};

struct NavPlanResult {
    bool ok{false};
    std::string map_id;
    int expanded_nodes{0};
    double total_cost_m{0.0};
    std::vector<WorldPoint2D> waypoints;
    std::string message;
};

class GridNavPlanner {
public:
    bool init(const PakArchive& pak);
    std::vector<std::string> available_maps() const;

    NavPlanResult plan_path(std::string_view map_id, double start_x, double start_z, double goal_x, double goal_z,
                            const JsonVal& nav_cfg, const std::vector<ZiplineNode>& ziplines = {}) const;

private:
    struct GridMapMeta {
        std::string name;
        std::string pak_path;
        int width{0};
        int height{0};
        float origin_x{0.0f};
        float origin_z{0.0f};
        float cell_size{1.0f};
        std::uint32_t raw_size{0};
        std::uint32_t comp_size{0};
        bool is_lzma{false};
    };
    const PakArchive* pak_{nullptr};
    std::unordered_map<std::string, GridMapMeta> grids_;
};

struct OverlayBoxItem {
    RectI rect;
    std::string label;
    std::uint32_t color_argb{0xFFFFFA00u};
};

struct OverlayFrameState {
    bool active{false};
    bool has_arrow{false};
    double arrow_angle_deg{0.0};
    std::string status_banner;
    std::vector<OverlayBoxItem> boxes;
};

struct CombatDecisionSnapshot {
    std::string mode{"伤害优先排轴"};
    CombatHudSnapshot hud{};
    std::string chosen_action{"idle"};
    std::string reason{"等待战斗帧"};
    bool battle_ended{false};
    std::vector<std::string> recent_actions;
};

struct LogEntry {
    std::string timestamp;
    std::string level; // INFO, WARN, ERROR, DEBUG
    std::string source;
    std::string message;
};

struct ScriptEntry {
    std::string name;
    std::filesystem::path path;
    std::string description;
    int step_count{0};
};

struct PluginEntry {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    bool enabled{true};
    std::filesystem::path path;
};

enum class RunStatus {
    Idle = 0,
    Running,
    Paused,
    Stopping
};

class CombatScheduler {
public:
    bool init(const PakArchive& pak);
    CombatDecisionSnapshot decide_next(const CombatHudSnapshot& hud, const JsonVal& battle_cfg, bool battle_end_yolo);
    void reset();

private:
    struct CharSkillMeta {
        std::string id;
        double skill_cost{1.0};
        double combo_cd{12.0};
        double damage_weight{1.0};
    };
    std::unordered_map<std::string, CharSkillMeta> char_skills_;
    std::size_t seq_cursor_{0};
    std::deque<std::string> history_;
    std::chrono::steady_clock::time_point last_action_at_{};
};

class TaskEngine {
public:
    TaskEngine(const PakArchive& pak, AppConfigStore& store, Win32Device& device);
    ~TaskEngine();

    bool init(const std::filesystem::path& app_root, std::string* err = nullptr);

    RunStatus status() const noexcept { return status_.load(std::memory_order_acquire); }
    std::string active_task_name() const;
    std::string active_stage_detail() const;

    bool start_daily();
    bool start_task(std::string_view class_or_name);
    void toggle_pause();
    void stop();

    bool is_trigger_enabled(std::string_view class_name) const;
    void set_trigger_enabled(std::string_view class_name, bool enabled);

    TemplateBank& templates() noexcept { return templates_; }
    OcrEngine& ocr() noexcept { return ocr_; }
    YoloDetector& yolo() noexcept { return yolo_; }
    const GridNavPlanner& nav() const noexcept { return nav_; }
    CombatDecisionSnapshot latest_combat_decision() const;
    OverlayFrameState latest_overlay_state() const;
    FrameBuffer latest_captured_frame() const;
    JsonVal latest_detected_boxes_json() const;

    std::vector<ScriptEntry> list_scripts() const;
    bool create_sample_script(std::string_view name, std::string* err = nullptr);
    bool run_script(const std::filesystem::path& path);

    std::vector<PluginEntry> list_plugins() const;
    bool import_plugin_manifest(const std::filesystem::path& path, std::string* err = nullptr);
    void set_plugin_enabled(std::string_view id, bool enabled);

    void log(std::string_view level, std::string_view src, std::string_view msg);
    std::vector<LogEntry> recent_logs(std::size_t max_count = 300) const;
    void clear_logs();

private:
    void worker_main(std::string task_class);
    bool wait_or_abort(int ms);
    void execute_daily_pipeline();
    void execute_single_domain_task(const TaskSchema& schema, std::string_view account_id);
    void execute_combat_step(const JsonVal& battle_cfg);
    void trigger_loop();

    const PakArchive& pak_;
    AppConfigStore& store_;
    Win32Device& device_;
    std::filesystem::path app_root_;

    TemplateBank templates_;
    OcrEngine ocr_;
    YoloDetector yolo_;
    GridNavPlanner nav_;
    CombatScheduler combat_;
    std::unique_ptr<WorldLocalizer> localizer_;
    std::unique_ptr<ItemNavigatorState> item_nav_;

    std::atomic<RunStatus> status_{RunStatus::Idle};
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> quit_triggers_{false};
    std::thread worker_thread_;
    std::thread trigger_thread_;

    mutable std::mutex state_mutex_;
    std::string active_task_;
    std::string active_stage_;
    std::unordered_map<std::string, bool> trigger_enabled_;
    CombatDecisionSnapshot latest_combat_{};
    OverlayFrameState latest_overlay_{};
    FrameBuffer latest_frame_{};
    std::vector<PluginEntry> plugins_;
    bool daily_boat_confirmed_{false};

    mutable std::mutex log_mutex_;
    std::deque<LogEntry> logs_;
    std::filesystem::path log_file_path_;
};

} // namespace okef
