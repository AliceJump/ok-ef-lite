#pragma once

#include "../core/config_store.h"
#include "../core/pak_archive.h"
#include "../infer/ai_perception.h"
#include "../platform/win32_device.h"
#include "../vision/vision_avx2.h"
#include "task_engine.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace okef {

// Converts Python ok-script box_of_screen(x1, y1, x2, y2) [left, top, right, bottom] to NormBox {x, y, w, h}
constexpr NormBox box_ltrb(double x1, double y1, double x2, double y2) noexcept {
    return NormBox{x1, y1, (x2 > x1 ? x2 - x1 : 0.0), (y2 > y1 ? y2 - y1 : 0.0)};
}

namespace ScreenPos {
inline constexpr NormBox kFull = box_ltrb(0.0, 0.0, 1.0, 1.0);
inline constexpr NormBox kTopLeft = box_ltrb(0.0, 0.0, 0.5, 0.5);
inline constexpr NormBox kTopRight = box_ltrb(0.5, 0.0, 1.0, 0.5);
inline constexpr NormBox kBottomLeft = box_ltrb(0.0, 0.5, 0.5, 1.0);
inline constexpr NormBox kBottomRight = box_ltrb(0.5, 0.5, 1.0, 1.0);
inline constexpr NormBox kBottomRightQuarter = box_ltrb(0.75, 0.75, 1.0, 1.0);
inline constexpr NormBox kLeft = box_ltrb(0.0, 0.0, 0.5, 1.0);
inline constexpr NormBox kRight = box_ltrb(0.5, 0.0, 1.0, 1.0);
inline constexpr NormBox kTop = box_ltrb(0.0, 0.0, 1.0, 0.5);
inline constexpr NormBox kBottom = box_ltrb(0.0, 0.5, 1.0, 1.0);
inline constexpr NormBox kCenter = box_ltrb(0.25, 0.25, 0.75, 0.75);
} // namespace ScreenPos

struct AutoPickRules {
    static bool should_skip_pick(std::string_view item_name, bool skip_producible = true) noexcept;
    static bool is_whitelisted(std::string_view item_name) noexcept;
};

struct ZhEnData {
    static std::string_view translate_item_en(std::string_view item_zh) noexcept;
    static std::string_view warehouse_category_en(std::string_view category_zh) noexcept;
};

class TaskContext {
public:
    using WaitFn = std::function<bool(int)>;
    using LogFn = std::function<void(std::string_view, std::string_view)>;
    using OverlayFn = std::function<void(const FrameBuffer&, std::string_view, const std::vector<OverlayBoxItem>&)>;
    using ArrowOverlayFn = std::function<void(bool, double, std::string_view, const std::vector<OverlayBoxItem>&)>;

    TaskContext(const PakArchive& pak,
                AppConfigStore& store,
                Win32Device& device,
                TemplateBank& templates,
                OcrEngine& ocr,
                std::string task_name,
                WaitFn wait_fn,
                LogFn log_fn,
                OverlayFn overlay_fn = {},
                bool* daily_boat_confirmed = nullptr);

    void set_arrow_overlay_callback(ArrowOverlayFn fn) { arrow_overlay_fn_ = std::move(fn); }
    void publish_arrow_overlay(bool has_arrow, double angle_deg, std::string_view banner,
                               const std::vector<OverlayBoxItem>& boxes = {});

    // Pure testable static helpers
    static std::string select_resolution_feature(const TemplateBank& bank, std::string_view base_name, int frame_w);
    static std::string resolve_hotkey(const JsonVal& hotkey_cfg, std::string_view logical_key);
    static bool parse_ticket_pair(std::string_view ocr_text, int& cur_out, int& max_out) noexcept;
    static bool parse_price_int(std::string_view ocr_text, int& val_out) noexcept;
    static int calc_demo_draw_level(int tip_cx, int frame_w) noexcept;
    static std::optional<int> edit_distance_utf8(std::string_view left, std::string_view right,
                                                 std::optional<int> max_dist = std::nullopt);
    static FrameBuffer apply_hsv_isolator(const ImageView& src, std::string_view hsv_preset, bool invert = false);

    // Context & timing
    const PakArchive& pak() const noexcept { return pak_; }
    AppConfigStore& store() const noexcept { return store_; }
    AppConfigStore& store() noexcept { return store_; }
    Win32Device& device() noexcept { return device_; }
    TemplateBank& templates() noexcept { return templates_; }
    OcrEngine& ocr() noexcept { return ocr_; }

    bool sleep_ms(int ms);
    bool sleep_s(double sec);
    double once_sleep_s() const;
    void log_info(std::string_view msg);
    void log_warn(std::string_view msg);
    void log_debug(std::string_view msg);
    void set_stage_banner(std::string_view banner);

    // Frame & perception primitives
    bool capture(FrameBuffer& out);
    const FrameBuffer& last_frame() const noexcept { return frame_; }
    int frame_width() const noexcept { return frame_.width > 0 ? frame_.width : 1920; }
    int frame_height() const noexcept { return frame_.height > 0 ? frame_.height : 1080; }
    RectI to_roi(NormBox nb, int pad_px = 0) const noexcept;
    std::string res_feature(std::string_view base_name) const;

    MatchHit find_feature_in_frame(const FrameBuffer& fb, std::string_view name,
                                   std::optional<NormBox> box = std::nullopt,
                                   double threshold = 0.78, bool use_default_roi = true);
    MatchHit find_feature(std::string_view name, std::optional<NormBox> box = std::nullopt,
                          double threshold = 0.78, bool refresh = true);
    MatchHit find_feature_hsv(std::string_view name, std::optional<NormBox> box,
                              std::string_view hsv_preset, bool invert = false,
                              double threshold = 0.75, bool refresh = true);
    std::vector<MatchHit> find_features(std::string_view name, std::optional<NormBox> box = std::nullopt,
                                        double threshold = 0.78, int max_hits = 10, bool refresh = true);
    MatchHit wait_feature_any(std::span<const std::string_view> names, std::optional<NormBox> box = std::nullopt,
                              double timeout_s = 5.0, double threshold = 0.78);
    MatchHit wait_feature(std::string_view name, std::optional<NormBox> box = std::nullopt,
                          double timeout_s = 5.0, double threshold = 0.78);
    bool wait_click_feature(std::string_view name, std::optional<NormBox> box = std::nullopt,
                            double timeout_s = 5.0, double threshold = 0.78, int settle_ms = 380);

    std::vector<OcrBoxLine> ocr_region(std::optional<NormBox> box = std::nullopt, bool refresh = true,
                                       double min_conf = 0.45);
    std::vector<OcrBoxLine> ocr_region_hsv(NormBox box, std::string_view hsv_preset, bool invert = false,
                                           bool refresh = true, double min_conf = 0.40);
    std::optional<OcrBoxLine> find_ocr_any(std::span<const std::string_view> substrs,
                                           std::optional<NormBox> box = std::nullopt, bool refresh = true);
    std::optional<OcrBoxLine> find_ocr(std::string_view substr, std::optional<NormBox> box = std::nullopt,
                                       bool refresh = true);
    std::optional<OcrBoxLine> wait_ocr_any(std::span<const std::string_view> substrs,
                                           std::optional<NormBox> box = std::nullopt, double timeout_s = 5.0);
    std::optional<OcrBoxLine> wait_ocr(std::string_view substr, std::optional<NormBox> box = std::nullopt,
                                       double timeout_s = 5.0);
    std::optional<OcrBoxLine> wait_click_ocr_any(std::span<const std::string_view> substrs,
                                                 std::optional<NormBox> box = std::nullopt,
                                                 double timeout_s = 5.0, int settle_ms = 380);
    std::optional<OcrBoxLine> wait_click_ocr(std::string_view substr, std::optional<NormBox> box = std::nullopt,
                                             double timeout_s = 5.0, int settle_ms = 380);

    // Input, movement & color helpers
    bool click_box(RectI r, int settle_ms = 320);
    bool click_px(int x, int y, int settle_ms = 320);
    bool click_norm(double nx, double ny, int settle_ms = 320);
    bool middle_click_norm(double nx = 0.50, double ny = 0.50, int settle_ms = 200);
    bool alt_click_box(RectI r, int settle_ms = 350);
    bool ctrl_click_box(RectI r, int settle_ms = 350);
    bool scroll_norm(double nx, double ny, int ticks, int settle_ms = 280);
    bool press_key(std::string_view logical_key, int settle_ms = 320, int hold_ms = 45);
    bool hold_key_ms(std::string_view logical_key, int duration_ms, bool sprint = false);
    bool dodge_forward(int settle_ms = 260);
    bool align_x_to_center(int target_cx, double deadzone_ratio = 0.035, double gain_px_per_norm = 420.0);

    bool rotate_search(const std::function<bool()>& check_fn, int segments = 40, double step_ratio = 0.10,
                       int detection_mult = 2, int pitch_amp_1080p = 240, int pitch_cycles = 5);
    bool strafe_search(const std::function<bool()>& check_fn, int passes = 3, double duration_s = 0.20,
                       double timeout_s = -1.0, bool reset_pos = false);
    bool hold_and_detect(std::string_view key, const std::function<bool()>& check_fn, double duration_s,
                         double poll_s = 0.05);

    double color_percentage(NormBox box, std::uint8_t r_min, std::uint8_t r_max,
                            std::uint8_t g_min, std::uint8_t g_max,
                            std::uint8_t b_min, std::uint8_t b_max, bool refresh = true);
    bool click_until_color(double click_nx, double click_ny, NormBox check_box,
                           std::uint8_t r_min, std::uint8_t r_max,
                           std::uint8_t g_min, std::uint8_t g_max,
                           std::uint8_t b_min, std::uint8_t b_max,
                           double min_pct = 0.80, int max_retries = 8);
    bool wait_ui_stable(double timeout_s = 4.0, double interval_s = 0.22, double max_luma_diff = 3.5);

    // GameFlowMixin, Common, MapMixin & RegionScopeMixin state machines (1:1 port of BaseEfTask)
    bool in_world(bool refresh = true);
    bool in_combat_world(bool refresh = true);
    bool is_main(bool use_esc);
    bool ensure_main(bool use_esc = true, double timeout_s = 90.0);
    bool click_confirm(double timeout_s = 5.0);
    bool wait_pop_up(double timeout_s = 12.0);
    bool skip_dialog(double timeout_s = 60.0);
    bool safe_back_feature(std::string_view feature, std::optional<NormBox> box = std::nullopt, double timeout_s = 30.0);
    bool safe_back_ocr(std::span<const std::string_view> substrs, std::optional<NormBox> box = std::nullopt,
                       double timeout_s = 30.0);
    bool in_map(bool refresh = true);
    bool ensure_map(double timeout_s = 30.0);
    bool transfer_to_home_point(NormBox side_box = ScreenPos::kLeft, bool should_check_out_boat = false);
    bool enter_home_room_list(double timeout_s = 6.0);
    bool detect_ticket_number(int& cur, int& max_cap,
                              NormBox box = box_ltrb(1400.0 / 1920.0, 0.0, 1.0, 70.0 / 1080.0));
    bool plus_max();
    bool to_model_area(std::string_view area_zh, std::string_view model_zh = {});
    bool switch_to_area_delivery_list(std::string_view target_area_zh);
    bool ensure_in_friend_boat(double timeout_s = 60.0);
    bool zoom_map_out();
    bool clear_icon_in_map(std::string_view reserve_icon = {}, bool by_ocr = false);
    bool wait_click_transfer_go();
    bool wait_for_transfer_arrival(double timeout_s = 90.0);
    bool to_near_transfer_point(bool need_track,
                                std::span<const std::string_view> location_candidates = {},
                                std::string* out_location = nullptr,
                                std::string_view reserve_icon = {});
    bool task_to_transfer_point(std::span<const std::string_view> location_candidates = {},
                                std::string* out_location = nullptr);
    std::vector<std::string> get_region_areas(const JsonVal& task_cfg) const;

    // Data helpers from okef.pak
    std::string lookup_warehouse_category_en(std::string_view item_zh) const;
    std::vector<std::string> contact_portrait_templates() const;

private:
    void publish_overlay(const std::vector<OverlayBoxItem>& boxes);

    const PakArchive& pak_;
    AppConfigStore& store_;
    Win32Device& device_;
    TemplateBank& templates_;
    OcrEngine& ocr_;
    std::string task_name_;
    std::string stage_banner_;
    WaitFn wait_fn_;
    LogFn log_fn_;
    OverlayFn overlay_fn_;
    ArrowOverlayFn arrow_overlay_fn_;
    bool local_boat_confirmed_{false};
    bool* daily_boat_confirmed_{nullptr};
    bool logged_in_{false};
    std::chrono::steady_clock::time_point next_esc_recovery_at_{};
    FrameBuffer frame_;
};

} // namespace okef
