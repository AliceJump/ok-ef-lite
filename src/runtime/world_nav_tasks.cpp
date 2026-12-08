#include "world_nav_tasks.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace okef {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string format_round3(double v) {
    double r = std::round(v * 1000.0) / 1000.0;
    if (std::abs(r) < 1e-9)
        r = 0.0;
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%.3f", r);
    std::string s(buf);
    while (s.size() > 2 && s.back() == '0' && s[s.size() - 2] != '.')
        s.pop_back();
    if (s.size() >= 2 && s.ends_with(".0") && std::abs(r - std::round(r)) < 1e-9) {
        // Python round(12.0, 3) on float prints "12.0", round(12.34, 3) prints "12.34"
    }
    return s;
}

enum class ObsTransferKind {
    QuickDelegate = 0,
    MapTopLeft,
    MapBottomRight,
    ShoudunControlArea
};

struct KeyStep {
    std::string_view key;
    int duration_ms;
    bool sprint;
};

struct ObservationRouteSpec {
    std::string_view key;
    std::string_view zh_cn;
    std::string_view zh_tw;
    std::string_view en_us;
    bool use_contains; // false = edit_distance<=1, true = substring contains
    std::string_view photo_dir; // "left", "right", "up", "down"
    ObsTransferKind transfer_kind;
    bool has_grid_goal;
    double goal_x;
    double goal_z;
    std::array<KeyStep, 4> pre_steps;
    int pre_step_count;
};

constexpr ObservationRouteSpec kObservationRoutes[28] = {
    {"cloudrest_eco_site", "栖云生态点", "棲雲生態點", "Cloudrest Eco-Site", false, "left",
     ObsTransferKind::ShoudunControlArea, true, -1466.77, -1393.27, {}, 0},
    {"tree_of_the_old_courtyard", "旧庭树", "舊庭樹", "Tree of the Old Courtyard", false, "right",
     ObsTransferKind::QuickDelegate, true, -1322.59, -1001.68, {{{"w", 1000, true}, {"a", 3000, true}}}, 2},
    {"water_temperature_controller", "净水温控装置", "淨水溫控裝置", "Water Temperature Controller", false, "left",
     ObsTransferKind::QuickDelegate, true, -1595.80, -1081.94, {}, 0},
    {"serenity_garden_tianshi_pillar", "安思园的天师桩", "安思園的天師樁", "Serenity Garden Tianshi Pillar", false, "up",
     ObsTransferKind::QuickDelegate, true, -1670.55, -1299.16, {}, 0},
    {"indoor_crops", "室内作物", "室內作物", "Indoor Crops", false, "left",
     ObsTransferKind::QuickDelegate, true, -1371.23, -540.71, {}, 0},
    {"hanging_vines", "垂藤", "垂藤", "Hanging Vines", false, "right",
     ObsTransferKind::MapBottomRight, true, -1359.50, -1127.50, {}, 0},
    {"plant_observation", "植物观察点", "植物觀察點", "Flora Observation Point", false, "right",
     ObsTransferKind::MapBottomRight, true, -1334.30, -1101.30, {}, 0},
    {"seven_color_scale", "七彩鳞", "七彩鱗", "Rainbow Fin", false, "right",
     ObsTransferKind::QuickDelegate, true, -1102.26, -1765.04, {}, 0},
    {"autumn_gold", "金秋时", "金秋時", "Autumn Gold", false, "right",
     ObsTransferKind::QuickDelegate, true, -1628.62, -1267.79, {}, 0},
    {"ancient_tree", "古树", "古樹", "Ancient Tree", true, "up",
     ObsTransferKind::QuickDelegate, true, -957.16, -1636.97, {}, 0},
    {"pool_lotus", "小池荷", "小池荷", "Pool Lotus", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {{{"w", 500, false}, {"d", 3000, false}}}, 2},
    {"vigorous_cistern_slug", "充满活力的蓄水源石虫", "充滿活力的蓄水源石蟲", "Vigorous Cistern Originium Slug", false, "left",
     ObsTransferKind::QuickDelegate, true, -1068.79, -559.33, {}, 0},
    {"cistern_originium_slugs", "蓄水源石虫", "蓄水源石蟲", "Cistern Originium Slugs", false, "left",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {{{"s", 7000, true}}}, 1},
    {"thillu", "表象", "表象", "Aethillu", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"peach_tree", "桃树", "桃樹", "Peach Tree", true, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"pier_waterwheel", "码头水车", "碼頭水車", "Pier Waterwheel", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"annular_waterfall", "环形瀑布", "環形瀑布", "Annular Waterfall", false, "up",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0,
     {{{"a", 500, false}, {"w", 5000, true}, {"d", 2000, true}, {"w", 1000, true}}}, 4},
    {"eternal_sunset", "栖霞驻影", "棲霞駐影", "Eternal Sunset", false, "up",
     ObsTransferKind::MapTopLeft, true, -908.95, -1179.31, {}, 0},
    {"collapsed_tianshi_pillar", "倒塌的天师桩", "倒塌的天師樁", "Collapsed Tianshi Pillar", false, "right",
     ObsTransferKind::QuickDelegate, true, -1166.03, -1711.93, {}, 0},
    {"mini_shellbeast", "小壳兽", "小殼獸", "Mini Shellbeast", false, "left",
     ObsTransferKind::QuickDelegate, true, -1454.48, -545.85, {}, 0},
    {"xiranite_nexus", "枢壤仪", "樞壤儀", "Xiranite Nexus", false, "right",
     ObsTransferKind::QuickDelegate, true, -1433.03, -503.42, {}, 0},
    {"feranmut_heart", "巨兽心脏", "巨獸心臟", "Feranmut Heart", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"observant_fowlbeast", "东张西望", "東張西望", "Observant", true, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"water_lantern_bug", "水灯虫", "水燈蟲", "Waterlamp", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"withered_branches", "枯枝", "枯枝", "Withered Branches", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"cleansing_jade", "漱玉", "漱玉", "Cleansing Jade", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {}, 0},
    {"glowing_lankybeast", "肚子鼓气后发光的吐虫长股兽", "肚子鼓氣後發光的吐蟲長股獸",
     "Inflated and Glowing Bugspitting Lankybeast", false, "right",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {{{"s", 1000, true}, {"d", 3000, true}}}, 2},
    {"mysterious_graffiti", "谜之生物的涂鸦", "謎之生物的塗鴉", "Mysterious Cryptid Graffiti", false, "down",
     ObsTransferKind::QuickDelegate, false, 0.0, 0.0, {{{"w", 2000, true}}}, 1},
};

const ObservationRouteSpec* find_observation_spec(std::string_view key) noexcept {
    for (const auto& r : kObservationRoutes) {
        if (r.key == key)
            return &r;
    }
    return nullptr;
}

} // namespace

// ============================================================================
// 1. WorldLocalizer (Experimental /api/state + Visual Minimap Odometry Fusion)
// ============================================================================

void WorldLocalizer::invalidate() noexcept {
    has_anchor_ = false;
    prev_minimap_patch_ = FrameBuffer{};
}

void WorldLocalizer::set_transfer_anchor(std::string_view map_id, double x, double y, double z) noexcept {
    has_anchor_ = true;
    anchor_map_id_ = map_id.empty() ? "map02" : std::string(map_id);
    est_x_ = x;
    est_y_ = y;
    est_z_ = z;
    prev_minimap_patch_ = FrameBuffer{};
}

WorldPoseState WorldLocalizer::sample_pose(TaskContext& ctx, std::string_view fallback_map_id) {
    WorldPoseState out;
    JsonVal pos_cfg = ctx.store().get_global_config("Position Config");
    const bool use_exp = pos_cfg.get("使用实验技术").as_bool(false);
    const int exp_port = static_cast<int>(pos_cfg.get("实验技术端口").as_int(8765));
    const bool auto_relogin = pos_cfg.get("抓包失败时自动重新登录").as_bool(true);

    if (use_exp) {
        PosePacket pkt = Win32Device::poll_experimental_pose(exp_port);
        if (pkt.valid) {
            relogin_attempts_ = 0;
            out.valid = true;
            out.trusted = true;
            out.map_id = pkt.map_id;
            out.x = pkt.x;
            out.y = pkt.y;
            out.z = pkt.z;
            out.has_heading = pkt.has_heading;
            out.heading_deg = pkt.heading_deg;
            out.heading_score = pkt.has_heading ? 1.0 : 0.0;
            out.source = "capture";
            set_transfer_anchor(out.map_id, out.x, out.y, out.z);
            return out;
        }

        if ((pkt.health_state == "no_connection" || pkt.health_state == "missed_handshake") &&
            auto_relogin && relogin_attempts_ < 3 &&
            std::chrono::steady_clock::now() >= next_relogin_allowed_ &&
            !ctx.find_feature("logout", std::nullopt, 0.74, true).found) {
            ++relogin_attempts_;
            next_relogin_allowed_ = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            ctx.log_warn("实验定位源错过握手，自动退回登录页重建 TCP 连接 (" +
                         std::to_string(relogin_attempts_) + "/3)");
            if (LoginFlow::relogin_same_account(ctx)) {
                PosePacket after = Win32Device::poll_experimental_pose(exp_port);
                if (after.valid) {
                    relogin_attempts_ = 0;
                    out.valid = true;
                    out.trusted = true;
                    out.map_id = after.map_id;
                    out.x = after.x;
                    out.y = after.y;
                    out.z = after.z;
                    out.has_heading = after.has_heading;
                    out.heading_deg = after.heading_deg;
                    out.heading_score = after.has_heading ? 1.0 : 0.0;
                    out.source = "capture";
                    set_transfer_anchor(out.map_id, out.x, out.y, out.z);
                    return out;
                }
            }
        }
    }

    // Visual minimap heading & keyframe ZNCC visual odometry
    FrameBuffer fb;
    if (!ctx.capture(fb) || fb.empty())
        return out;

    out.source = "visual_map";
    if (const FrameBuffer* arrow = ctx.templates().arrow_image_for_width(fb.width)) {
        // Centered on upstream minimap arrow pivot (215 / 2560, 222 / 1440)
        RectI mm_center = NormBox{215.0 / 2560.0 - 0.018, 222.0 / 1440.0 - 0.032, 0.036, 0.064}.to_pixels(fb.width, fb.height);
        auto hd = detect_arrow_heading(fb.view().subview(mm_center), arrow->view(), 0.55);
        if (hd.valid) {
            out.has_heading = true;
            out.heading_deg = hd.angle_deg;
            out.heading_score = hd.score;
        }
    }

    RectI mm_full = NormBox{0.040, 0.070, 0.110, 0.195}.to_pixels(fb.width, fb.height);
    if (!mm_full.empty()) {
        // Extract inner 56% patch as keyframe template to track translation across frames
        RectI inner{mm_full.x + mm_full.w * 22 / 100,
                    mm_full.y + mm_full.h * 22 / 100,
                    mm_full.w * 56 / 100,
                    mm_full.h * 56 / 100};
        if (!prev_minimap_patch_.empty() && has_anchor_ &&
            prev_minimap_patch_.width == inner.w && prev_minimap_patch_.height == inner.h) {
            MatchHit odom = match_template_zncc_avx2(fb.view().subview(mm_full), prev_minimap_patch_.view(), 0.62);
            if (odom.found) {
                const int expected_x = mm_full.w * 22 / 100;
                const int expected_y = mm_full.h * 22 / 100;
                const int shift_px_x = odom.box.x - expected_x;
                const int shift_px_y = odom.box.y - expected_y;
                if (std::abs(shift_px_x) >= 2 || std::abs(shift_px_y) >= 2) {
                    const double scale = ctx.store().nav_profile_for_width(fb.width).scale;
                    // Minimap terrain shifts opposite to player motion; +X is East (right), +Z is North (up)
                    double dx_m = std::clamp(-shift_px_x * scale, -18.0, 18.0);
                    double dz_m = std::clamp(shift_px_y * scale, -18.0, 18.0);
                    est_x_ += dx_m;
                    est_z_ += dz_m;
                }
            }
        }

        prev_minimap_patch_.allocate(inner.w, inner.h);
        for (int y = 0; y < inner.h; ++y) {
            const auto* srow = fb.pixels.data() + static_cast<std::size_t>(inner.y + y) * fb.width + inner.x;
            auto* drow = prev_minimap_patch_.pixels.data() + static_cast<std::size_t>(y) * inner.w;
            std::copy_n(srow, inner.w, drow);
        }
    }

    if (has_anchor_) {
        out.valid = true;
        out.trusted = true;
        out.map_id = anchor_map_id_;
        out.x = est_x_;
        out.y = est_y_;
        out.z = est_z_;
    } else {
        out.map_id = std::string(fallback_map_id);
    }
    return out;
}

// ============================================================================
// 2. ZipLineRunner & GridNavigationRunner
// ============================================================================

double GridNavigationRunner::bearing_to_point_deg(double from_x, double from_z, double to_x, double to_z) noexcept {
    double dx = to_x - from_x;
    double dz = to_z - from_z;
    double deg = std::atan2(dx, dz) * (180.0 / kPi);
    deg = std::fmod(deg, 360.0);
    if (deg < 0.0)
        deg += 360.0;
    return deg;
}

double GridNavigationRunner::shortest_yaw_delta_deg(double current_deg, double target_deg) noexcept {
    double diff = std::fmod(target_deg - current_deg + 540.0, 360.0) - 180.0;
    return diff;
}

int GridNavigationRunner::compass_index_8(double dx, double dz) noexcept {
    double deg = std::atan2(dx, dz) * (180.0 / kPi);
    deg = std::fmod(deg, 360.0);
    if (deg < 0.0)
        deg += 360.0;
    return static_cast<int>(std::floor((deg + 22.5) / 45.0)) % 8;
}

std::string_view GridNavigationRunner::compass_label_zh(int idx_0_to_7) noexcept {
    static constexpr std::string_view kLabels[8] = {"北", "东北", "东", "东南", "南", "西南", "西", "西北"};
    return kLabels[((idx_0_to_7 % 8) + 8) % 8];
}

bool ZipLineRunner::try_board_and_ride_zipline(TaskContext& ctx, std::optional<double> target_bearing_deg) {
    // 1. Check for nearby zipline prompt
    bool boarded = false;
    if (ctx.find_feature("climb_the_zip_line", std::nullopt, 0.74, true).found ||
        ctx.find_ocr("滑索", ScreenPos::kRight, false).has_value()) {
        ctx.press_key("f", 900);
        boarded = true;
    } else {
        boarded = ctx.strafe_search(
            [&]() {
                return ctx.find_feature("climb_the_zip_line", std::nullopt, 0.74, true).found;
            },
            2, 0.22, 4.0, false);
        if (boarded)
            ctx.press_key("f", 900);
    }
    if (!boarded)
        return false;

    ctx.set_stage_banner("滑索导航 · 对准目标锚点并发射");
    if (target_bearing_deg.has_value()) {
        FrameBuffer fb;
        if (ctx.capture(fb) && !fb.empty()) {
            if (const FrameBuffer* arrow = ctx.templates().arrow_image_for_width(fb.width)) {
                RectI mm_center = NormBox{215.0 / 2560.0 - 0.018, 222.0 / 1440.0 - 0.032, 0.036, 0.064}.to_pixels(fb.width, fb.height);
                auto hd = detect_arrow_heading(fb.view().subview(mm_center), arrow->view(), 0.60);
                if (hd.valid) {
                    double delta = GridNavigationRunner::shortest_yaw_delta_deg(hd.angle_deg, *target_bearing_deg);
                    ctx.device().rotate_camera_yaw(delta);
                    ctx.sleep_ms(250);
                }
            }
        }
    }

    // Align toward objective dot or zipline target icon on screen
    static constexpr std::string_view kZipTargets[] = {
        "move_to_the_target",
        "move_to_the_target_2",
        "secondary_objective_direction_dot",
        "secondary_objective_direction_dot_light",
        "secondary_objective_direction_dot_light_two",
        "secondary_objective_direction_dot_light_three",
        "secondary_objective_direction_dot_light_fourth",
    };
    for (int scan = 0; scan < 8; ++scan) {
        MatchHit th = ctx.wait_feature_any(kZipTargets, std::nullopt, 0.4, 0.72);
        if (th.found) {
            ctx.align_x_to_center(th.box.cx(), 0.03, 420.0);
            break;
        }
        // Check HSV-isolated gold/white distance text near center
        auto gold_d = ctx.ocr_region_hsv(box_ltrb(0.38, 0.30, 0.62, 0.65), "GOLD_TEXT", false, false, 0.42);
        if (!gold_d.empty()) {
            ctx.align_x_to_center(gold_d.front().box.cx(), 0.03, 420.0);
            break;
        }
        ctx.device().rotate_camera_yaw(42.0);
        ctx.sleep_ms(180);
    }

    ctx.press_key("f", 800);
    // Wait for zipline ride to complete (in_world Esc icon returns & stabilizes)
    ctx.sleep_s(2.0);
    ctx.wait_for_transfer_arrival(25.0);
    return true;
}

bool GridNavigationRunner::navigate_grid_to(TaskContext& ctx,
                                            const GridNavPlanner& planner,
                                            WorldLocalizer& localizer,
                                            std::string_view map_id,
                                            double goal_x,
                                            double goal_z,
                                            double arrival_tol_m) {
    JsonVal nav_cfg = ctx.store().get_global_config("Nav Config");
    const bool plan_only = nav_cfg.get("仅规划不移动").as_bool(false);
    const double wait_pos_timeout = std::max(2.0, nav_cfg.get("等待定位超时(秒)").as_number(15.0));

    WorldPoseState pose;
    const auto wait_deadline = std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(static_cast<long long>(wait_pos_timeout * 1000.0));
    while (std::chrono::steady_clock::now() < wait_deadline) {
        if (!ctx.sleep_ms(0))
            return false;
        pose = localizer.sample_pose(ctx, map_id);
        if (pose.valid && pose.trusted)
            break;
        ctx.sleep_ms(250);
    }

    // If neither experimental capture nor transfer anchor is set yet, fall back to visual beacon / dead-reckoning origin
    if (!pose.valid) {
        ctx.log_warn("当前尚无绝对世界锚点，启用基于方向信标与航位推算的闭环推进");
        localizer.set_transfer_anchor(map_id.empty() ? "map02" : map_id, goal_x - 18.0, 0.0, goal_z - 18.0);
        pose = localizer.sample_pose(ctx, map_id);
    }

    std::string eff_map = !pose.map_id.empty() ? pose.map_id : (map_id.empty() ? "map02" : std::string(map_id));
    std::vector<ZiplineNode> ziplines;
    std::string content_tok = nav_cfg.get("真值content").as_string();
    if (!content_tok.empty() && nav_cfg.get("使用滑索路径").as_bool(true)) {
        std::string zerr;
        Win32Device::fetch_official_ziplines(content_tok, eff_map, ziplines, &zerr);
    }

    NavPlanResult plan = planner.plan_path(eff_map, pose.x, pose.z, goal_x, goal_z, nav_cfg, ziplines);
    if (!plan.ok || plan.waypoints.empty()) {
        ctx.log_warn("A* 网格规划失败: " + plan.message);
        return false;
    }

    if (plan_only) {
        ctx.log_info("仅规划模式: " + plan.message + " · 总代价=" + std::to_string(plan.total_cost_m) + "m");
        return true;
    }

    ctx.device().bring_to_front();
    int stuck_ticks = 0;
    double prev_x = pose.x, prev_z = pose.z;

    for (std::size_t wi = 1; wi < plan.waypoints.size(); ++wi) {
        const WorldPoint2D& wp = plan.waypoints[wi];
        const bool is_final = (wi + 1 == plan.waypoints.size());
        const double wp_tol = is_final ? arrival_tol_m : std::max(2.5, arrival_tol_m);

        for (int iter = 0; iter < 45; ++iter) {
            if (!ctx.sleep_ms(0))
                return false;
            pose = localizer.sample_pose(ctx, eff_map);
            double dist = std::hypot(wp.x - pose.x, wp.z - pose.z);
            if (dist <= wp_tol)
                break;

            double bearing = bearing_to_point_deg(pose.x, pose.z, wp.x, wp.z);
            char bbuf[128]{};
            std::snprintf(bbuf, sizeof(bbuf), "3D网格导航 [%zu/%zu] · 距离 %.1fm · 航向 %.0f°",
                          wi, plan.waypoints.size() - 1, dist, bearing);
            ctx.publish_arrow_overlay(true, bearing, bbuf);

            if (pose.has_heading) {
                double yaw_err = shortest_yaw_delta_deg(pose.heading_deg, bearing);
                if (std::abs(yaw_err) > 6.0)
                    ctx.device().rotate_camera_yaw(std::clamp(yaw_err, -95.0, 95.0));
            }

            if (wp.via_zipline) {
                if (ZipLineRunner::try_board_and_ride_zipline(ctx, bearing))
                    break;
            }

            const bool use_sprint = (dist > 8.5) && !wp.narrow_stop;
            const int move_ms = wp.narrow_stop ? 260 : static_cast<int>(std::clamp(dist * 115.0, 220.0, 750.0));
            if (!ctx.hold_key_ms("w", move_ms, use_sprint))
                return false;

            // Update dead-reckoning estimate when running purely on visual heading without packet capture
            WorldPoseState after = localizer.sample_pose(ctx, eff_map);
            if (after.source == "visual_map" && std::hypot(after.x - pose.x, after.z - pose.z) < 0.05) {
                double speed_mps = use_sprint ? 7.2 : 4.6;
                double step_m = speed_mps * (move_ms / 1000.0);
                double rad = bearing * (kPi / 180.0);
                localizer.set_transfer_anchor(eff_map, pose.x + std::sin(rad) * step_m, pose.y,
                                              pose.z + std::cos(rad) * step_m);
                after = localizer.sample_pose(ctx, eff_map);
            }

            if (std::hypot(after.x - prev_x, after.z - prev_z) < 0.55) {
                if (++stuck_ticks >= 3) {
                    ctx.log_info("导航检测到地形阻挡，执行横向脱困跳跃并重规划");
                    ctx.hold_key_ms((wi % 2 == 0) ? "a" : "d", 420, false);
                    ctx.press_key("space", 200);
                    stuck_ticks = 0;
                    NavPlanResult replan = planner.plan_path(eff_map, after.x, after.z, goal_x, goal_z, nav_cfg, ziplines);
                    if (replan.ok && replan.waypoints.size() >= 2) {
                        plan = std::move(replan);
                        wi = 0;
                        break;
                    }
                }
            } else {
                stuck_ticks = 0;
            }
            prev_x = after.x;
            prev_z = after.z;
        }
    }

    ctx.publish_arrow_overlay(false, 0.0, "网格导航已抵达目标点");
    return true;
}

// ============================================================================
// 3. ItemNavigatorState (Real-Time 3D Item Compass + Hold-Key Persistence)
// ============================================================================

void ItemNavigatorState::init(const PakArchive& pak, const std::filesystem::path& config_dir) {
    std::lock_guard<std::mutex> lk(mu_);
    if (initialized_)
        return;
    marked_path_ = config_dir / "marked_points.json";
    load_marked_nolock();

    if (PakView pv = pak.find("data/item_map_summary.json"); pv.valid()) {
        JsonVal root = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/item_map_summary.json");
        if (root.is_object()) {
            for (const auto& [map_type, items_obj] : root.as_object()) {
                if (!items_obj.is_object())
                    continue;
                auto& dst_map = summary_db_[map_type];
                for (const auto& [item_name, pts_arr] : items_obj.as_object()) {
                    if (!pts_arr.is_array())
                        continue;
                    auto& vec = dst_map[item_name];
                    vec.reserve(pts_arr.as_array().size());
                    for (const auto& pt : pts_arr.as_array()) {
                        vec.push_back({pt.get("x").as_number(), pt.get("y").as_number(), pt.get("z").as_number()});
                    }
                }
            }
        }
    }
    initialized_ = true;
}

void ItemNavigatorState::load_marked_nolock() {
    marked_.clear();
    std::string raw;
    if (!read_file_bytes(marked_path_, raw))
        return;
    JsonVal j = JsonVal::parse_or_null(raw);
    if (!j.is_object())
        return;
    for (const auto& [map_id, arr] : j.as_object()) {
        if (!arr.is_array())
            continue;
        auto& set_ref = marked_[map_id];
        for (const auto& item : arr.as_array()) {
            if (item.is_string())
                set_ref.insert(item.as_string());
        }
    }
}

void ItemNavigatorState::save_marked_nolock() {
    if (marked_path_.empty())
        return;
    JsonVal root = JsonVal::object();
    for (const auto& [map_id, set_ref] : marked_) {
        JsonVal arr = JsonVal::array();
        for (const auto& h : set_ref)
            arr.push_back(JsonVal(h));
        root.set(map_id, std::move(arr));
    }
    auto tmp = marked_path_;
    tmp += L".tmp";
    if (write_file_bytes(tmp, root.dump(2))) {
        std::error_code ec;
        std::filesystem::rename(tmp, marked_path_, ec);
        if (ec) {
            write_file_bytes(marked_path_, root.dump(2));
            std::filesystem::remove(tmp, ec);
        }
    }
}

void ItemNavigatorState::tick(TaskContext& ctx, WorldLocalizer& localizer, const JsonVal& cfg) {
    init(ctx.pak(), ctx.store().config_dir());

    std::vector<std::string> selected;
    for (const auto& v : cfg.get("选择物品").as_array()) {
        if (v.is_string() && !v.as_string().empty())
            selected.push_back(v.as_string());
    }
    if (selected.empty()) {
        ctx.publish_arrow_overlay(false, 0.0, "物品导航 · 请先在配置中选择目标物品");
        return;
    }

    WorldPoseState pose = localizer.sample_pose(ctx, "map02");
    if (!pose.valid || !pose.trusted || pose.map_id.empty()) {
        ctx.publish_arrow_overlay(false, 0.0, "物品导航 · 等待世界定位坐标锚定...");
        return;
    }

    std::lock_guard<std::mutex> lk(mu_);
    auto mit = summary_db_.find(pose.map_id);
    if (mit == summary_db_.end()) {
        ctx.publish_arrow_overlay(false, 0.0, "物品导航 · 当前地图无候选点位 (" + pose.map_id + ")");
        return;
    }

    const auto& marked_set = marked_[pose.map_id];
    const ItemPt* best_pt = nullptr;
    std::string best_name;
    std::string best_hash;
    double best_dxz = 1e30;

    for (const auto& item_nm : selected) {
        auto iit = mit->second.find(item_nm);
        if (iit == mit->second.end())
            continue;
        for (const auto& pt : iit->second) {
            std::string h = WorldNavTasks::make_item_point_hash(item_nm, pt.x, pt.y, pt.z);
            if (marked_set.find(h) != marked_set.end())
                continue;
            double d = std::hypot(pt.x - pose.x, pt.z - pose.z);
            if (d < best_dxz) {
                best_dxz = d;
                best_pt = &pt;
                best_name = item_nm;
                best_hash = std::move(h);
            }
        }
    }

    if (!best_pt) {
        ctx.publish_arrow_overlay(false, 0.0, "物品导航 · 当前地图所选物品已全部收集完毕");
        return;
    }

    const double dx = best_pt->x - pose.x;
    const double dz = best_pt->z - pose.z;
    double target_y = best_pt->y;
    if (best_name.starts_with("储藏箱"))
        target_y += -0.06055;
    std::optional<double> dy_height = target_y - pose.y;

    double angle_deg = GridNavigationRunner::bearing_to_point_deg(pose.x, pose.z, best_pt->x, best_pt->z);
    auto info_lines = WorldNavTasks::build_item_overlay_lines(best_name, dx, dz, best_dxz, dy_height);
    std::string banner;
    for (std::size_t i = 0; i < info_lines.size(); ++i) {
        if (i) banner += " | ";
        banner += info_lines[i];
    }
    ctx.publish_arrow_overlay(true, angle_deg, banner);

    // Hold-key collection marking within 20.0m XZ & Y
    const std::string mark_key = cfg.get("标记按键").is_string() && !cfg.get("标记按键").as_string().empty()
                                     ? cfg.get("标记按键").as_string()
                                     : "f";
    double hold_req_s = cfg.get("标记按住时长").as_number(2.0);
    if (!std::isfinite(hold_req_s) || hold_req_s <= 0.0)
        hold_req_s = 2.0;

    const bool near_ok = (best_dxz <= 20.0) && (std::abs(*dy_height) <= 20.0);
    const bool key_pressed = Win32Device::is_key_down_async(mark_key);

    if (near_ok && key_pressed) {
        if (!hold_active_ || locked_hash_ != best_hash || locked_map_ != pose.map_id) {
            hold_active_ = true;
            locked_hash_ = best_hash;
            locked_map_ = pose.map_id;
            hold_started_at_ = std::chrono::steady_clock::now();
        } else {
            double held_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - hold_started_at_).count();
            if (held_s >= hold_req_s) {
                marked_[pose.map_id].insert(best_hash);
                save_marked_nolock();
                ctx.log_info("物品导航已标记收集: " + best_name + " (" + best_hash + ")");
                hold_active_ = false;
                locked_hash_.clear();
            }
        }
    } else {
        hold_active_ = false;
        locked_hash_.clear();
    }
}

// ============================================================================
// 4. WorldNavTasks Pure Helpers & Task Implementations
// ============================================================================

bool WorldNavTasks::parse_wuling_wan_ticket(std::string_view text, int& ceiling_tier_out) noexcept {
    std::string clean;
    clean.reserve(text.size());
    for (char c : text) {
        if (c != ',' && c != ' ' && c != '\t')
            clean.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    const bool has_wan = (clean.find("万") != std::string::npos) || (clean.find('w') != std::string::npos);

    std::size_t i = 0;
    while (i < clean.size() && !(clean[i] >= '0' && clean[i] <= '9'))
        ++i;
    if (i >= clean.size())
        return false;
    std::size_t start = i;
    bool has_dot = false;
    while (i < clean.size() && ((clean[i] >= '0' && clean[i] <= '9') || (clean[i] == '.' && !has_dot))) {
        if (clean[i] == '.')
            has_dot = true;
        ++i;
    }
    double val = std::strtod(clean.substr(start, i - start).c_str(), nullptr);
    if (val <= 0.0)
        return false;
    if (has_wan || (has_dot && val < 100.0))
        val *= 10000.0;

    int raw_num = static_cast<int>(std::llround(val));
    // Ceiling-clamp into canonical Wuling delegation reward tiers
    static constexpr int kTiers[] = {66500, 73100, 79800, 119000, 159000, 163000};
    for (int t : kTiers) {
        if (raw_num <= t + 600) {
            ceiling_tier_out = t;
            return true;
        }
    }
    ceiling_tier_out = 163000;
    return true;
}

std::string_view WorldNavTasks::wuling_ticket_template_for_tier(int tier) noexcept {
    if (tier >= 163000) return "wuling_16_3w";
    if (tier >= 159000) return "wuling_15_9w";
    if (tier >= 119000) return "wuling_11_9w";
    if (tier >= 79800)  return "wuling_7_98w";
    if (tier >= 73100)  return "wuling_7_31w";
    return "wuling_6_65w";
}

std::string WorldNavTasks::normalize_observation_title(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80u) {
            if (std::isalnum(c))
                out.push_back(static_cast<char>(std::tolower(c)));
            ++i;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < text.size()) {
            // Skip common 2-byte Latin punctuation, keep letters like Æ/É lowered or verbatim
            out.append(text.substr(i, 2));
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < text.size()) {
            std::string_view seq = text.substr(i, 3);
            // Filter fullwidth CJK quotes/brackets/punctuation (U+3000..U+303F, U+2018..U+201F, U+FF00..U+FFEF)
            bool is_punct = (c == 0xE3 && static_cast<unsigned char>(seq[1]) == 0x80) ||
                            (c == 0xE2 && static_cast<unsigned char>(seq[1]) == 0x80) ||
                            (c == 0xEF && static_cast<unsigned char>(seq[1]) >= 0xBC &&
                             static_cast<unsigned char>(seq[1]) <= 0xBF);
            if (!is_punct)
                out.append(seq);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < text.size()) {
            out.append(text.substr(i, 4));
            i += 4;
        } else {
            ++i;
        }
    }
    return out;
}

std::string WorldNavTasks::match_observation_key(std::string_view raw_title) {
    std::string norm = normalize_observation_title(raw_title);
    if (norm.empty())
        return {};

    std::string matched;
    for (const auto& spec : kObservationRoutes) {
        std::array<std::string_view, 3> names = {spec.zh_cn, spec.zh_tw, spec.en_us};
        bool hit = false;
        for (auto nm : names) {
            std::string exp = normalize_observation_title(nm);
            if (exp.empty())
                continue;
            if (spec.use_contains) {
                if (norm.find(exp) != std::string::npos) {
                    hit = true;
                    break;
                }
            } else {
                if (TaskContext::edit_distance_utf8(norm, exp, 1).has_value()) {
                    hit = true;
                    break;
                }
            }
        }
        if (hit) {
            if (!matched.empty() && matched != spec.key)
                return {}; // Ambiguous match across multiple routes -> refuse to guess!
            matched = std::string(spec.key);
        }
    }
    return matched;
}

std::optional<std::string> WorldNavTasks::match_outpost_exchange_good(
    std::string_view ocr_name, std::span<const std::string_view> candidates) {
    std::string norm = normalize_observation_title(ocr_name);
    if (norm.empty())
        return std::nullopt;
    std::optional<std::string> best;
    int best_dist = 99;
    bool ambiguous = false;
    for (auto cand : candidates) {
        std::string cnorm = normalize_observation_title(cand);
        if (auto d = TaskContext::edit_distance_utf8(norm, cnorm, 1); d.has_value()) {
            if (*d < best_dist) {
                best_dist = *d;
                best = std::string(cand);
                ambiguous = false;
            } else if (*d == best_dist && best.has_value() && *best != cand) {
                ambiguous = true;
            }
        }
    }
    if (ambiguous)
        return std::nullopt;
    return best;
}

std::string WorldNavTasks::make_item_point_hash(std::string_view item_name, double x, double y, double z) {
    return std::string(item_name) + "|" + format_round3(x) + "|" + format_round3(y) + "|" + format_round3(z);
}

std::vector<std::string> WorldNavTasks::build_item_overlay_lines(std::string_view item_name,
                                                                 double dx,
                                                                 double dz,
                                                                 double dist_xz,
                                                                 std::optional<double> dy_height) {
    std::vector<std::string> out;
    if (!item_name.empty())
        out.emplace_back(item_name);

    int cidx = GridNavigationRunner::compass_index_8(dx, dz);
    std::string_view dir = GridNavigationRunner::compass_label_zh(cidx);
    char l2[96]{};
    std::snprintf(l2, sizeof(l2), "距离 %.1f · 方位 %.*s", dist_xz, static_cast<int>(dir.size()), dir.data());
    out.emplace_back(l2);

    if (!dy_height.has_value()) {
        out.emplace_back("高度未知");
    } else {
        const double dy = *dy_height;
        const char* hdir = (std::abs(dy) < 0.05) ? "同高" : (dy > 0.0 ? "上方" : "下方");
        char l3[96]{};
        std::snprintf(l3, sizeof(l3), "高度 %s %.1f", hdir, std::abs(dy));
        out.emplace_back(l3);
    }
    return out;
}

bool WorldNavTasks::try_dispatch(std::string_view class_name,
                                 TaskContext& ctx,
                                 const GridNavPlanner& planner,
                                 WorldLocalizer& localizer,
                                 ItemNavigatorState& item_nav,
                                 const JsonVal& cfg,
                                 std::string_view account_id,
                                 bool& handled) {
    handled = true;
    if (class_name == "RegionalBuildTask")
        return run_regional_build(ctx, cfg);
    if (class_name == "DeliverySendTask")
        return run_delivery_send(ctx, cfg);
    if (class_name == "TakeDeliveryTask")
        return run_take_delivery(ctx, cfg);
    if (class_name == "FarmRelatedTask")
        return run_farm_related(ctx, cfg);
    if (class_name == "EnvironmentMonitoringPhotoTask")
        return run_environment_monitoring_photo(ctx, planner, localizer, cfg);
    if (class_name == "DeliveryTask")
        return run_delivery_task(ctx, planner, localizer, cfg, account_id, false);
    if (class_name == "DailyDeliveryTask")
        return run_delivery_task(ctx, planner, localizer, cfg, account_id, true);
    if (class_name == "ItemNavigatorTask") {
        item_nav.tick(ctx, localizer, cfg);
        return true;
    }

    handled = false;
    return false;
}

bool WorldNavTasks::run_regional_build(TaskContext& ctx, const JsonVal& cfg) {
    if (!ctx.ensure_main())
        return false;

    JsonVal world_map = JsonVal::object();
    if (PakView pv = ctx.pak().find("data/world_map.json"); pv.valid()) {
        world_map = JsonVal::parse_or_null(pv.as_string());
        ctx.pak().evict_cached("data/world_map.json");
    }

    const bool do_outpost = cfg.get("自动据点兑换").as_bool(true);
    const bool do_market = cfg.get("自动弹性物资买卖").as_bool(true);
    const bool do_staple = cfg.get("购买常驻物资").as_bool(false);
    const int max_friends = std::clamp(static_cast<int>(cfg.get("最多拜访好友数").as_int(5)), 0, 20);

    for (const auto& area : ctx.get_region_areas(cfg)) {
        // 1. Outpost Management ("据点管理")
        if (do_outpost && ctx.to_model_area(area, "据点管理")) {
            ctx.set_stage_banner("地区建设 · " + area + " 据点货组兑换");
            std::vector<std::string> ex_strs;
            std::vector<std::string_view> ex_views;
            for (const auto& g : world_map.get("exchange_goods_dict").get(area).as_array()) {
                if (g.is_string())
                    ex_strs.push_back(g.as_string());
            }
            for (const auto& s : ex_strs)
                ex_views.push_back(s);

            for (const auto& outpost : world_map.get("outpost_dict").get(area).as_array()) {
                std::string op_name = outpost.as_string();
                if (op_name.empty())
                    continue;
                if (!ctx.wait_click_ocr(op_name, ScreenPos::kLeft, 2.5, 550).has_value())
                    continue;

                int cur_tk = 0, max_tk = 100000;
                if (ctx.detect_ticket_number(cur_tk, max_tk) && max_tk > 0 && cur_tk >= max_tk) {
                    ctx.log_info(op_name + " 调度券已达上限，跳过兑换");
                    continue;
                }

                if (ctx.wait_click_ocr("交易", ScreenPos::kBottomRight, 2.5, 550).has_value() ||
                    ctx.wait_click_feature("get_exchange_ticket", ScreenPos::kBottomRight, 2.0, 0.74, 550)) {
                    auto lines = ctx.ocr_region(ScreenPos::kCenter, true, 0.42);
                    for (const auto& ln : lines) {
                        if (match_outpost_exchange_good(ln.text, ex_views).has_value()) {
                            ctx.click_box(ln.box, 350);
                            ctx.plus_max();
                            ctx.wait_click_feature("market_minus_button", ScreenPos::kBottomRight, 1.0, 0.75, 250);
                        }
                    }
                    ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 2.5, 0.74, 550);
                    ctx.wait_pop_up(3.5);
                }
            }
            ctx.ensure_main();
        }

        // 2. Elastic Market Arbitrage ("物资调度" -> "弹性需求物资")
        if (do_market && ctx.to_model_area(area, "物资调度")) {
            ctx.set_stage_banner("地区建设 · " + area + " 弹性物资套利");
            if (ctx.wait_click_ocr("弹性", ScreenPos::kLeft, 3.5, 550).has_value() ||
                ctx.find_feature("market_good_icon", std::nullopt, 0.74, true).found) {
                // Buy undervalued elastic goods
                if (ctx.wait_click_ocr("买入", ScreenPos::kTop, 2.0, 450).has_value() || true) {
                    auto goods = ctx.find_features("market_good_icon", ScreenPos::kCenter, 0.74, 8, true);
                    for (const auto& g : goods) {
                        ctx.click_box(g.box, 350);
                        if (ctx.wait_click_feature("fill_max", ScreenPos::kBottomRight, 1.2, 0.74, 300) ||
                            ctx.plus_max()) {
                            ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 2.0, 0.74, 450);
                            ctx.wait_pop_up(3.0);
                        }
                    }
                }

                // Sell held elastic goods (optionally checking friend prices)
                if (ctx.wait_click_ocr("卖出", ScreenPos::kTop, 2.5, 500).has_value()) {
                    auto held = ctx.find_features("market_good_icon", ScreenPos::kLeft, 0.74, 6, true);
                    for (const auto& h : held) {
                        ctx.click_box(h.box, 400);
                        if (max_friends > 0 && ctx.wait_click_ocr("好友价格", ScreenPos::kRight, 2.0, 550).has_value()) {
                            if (ctx.wait_click_ocr("前往", ScreenPos::kRight, 2.5, 800).has_value() &&
                                ctx.ensure_in_friend_boat(35.0)) {
                                ctx.plus_max();
                                ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 3.0, 0.74, 550);
                                ctx.wait_pop_up(3.5);
                                ctx.ensure_main();
                                ctx.to_model_area(area, "物资调度");
                                ctx.wait_click_ocr("卖出", ScreenPos::kTop, 2.5, 500);
                                continue;
                            }
                        }
                        if (ctx.plus_max()) {
                            ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 2.5, 0.74, 500);
                            ctx.wait_pop_up(3.0);
                        }
                    }
                }
            }

            if (do_staple && ctx.wait_click_ocr("常驻", ScreenPos::kLeft, 2.5, 500).has_value()) {
                auto items = ctx.find_features("market_good_icon", ScreenPos::kCenter, 0.74, 6, true);
                for (const auto& it : items) {
                    ctx.click_box(it.box, 350);
                    if (ctx.plus_max()) {
                        ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 2.0, 0.74, 450);
                        ctx.wait_pop_up(3.0);
                    }
                }
            }
            ctx.ensure_main();
        }
    }
    return ctx.ensure_main();
}

bool WorldNavTasks::run_delivery_send(TaskContext& ctx, const JsonVal& cfg) {
    if (!ctx.ensure_main())
        return false;

    for (const auto& area : ctx.get_region_areas(cfg)) {
        ctx.set_stage_banner("委托转交 · " + area + " 领取报酬与派发");
        if (!ctx.to_model_area(area, "物资调度"))
            continue;
        ctx.wait_click_ocr("运送委托", ScreenPos::kLeft, 3.5, 550);
        ctx.switch_to_area_delivery_list(area);

        // 1. Claim finished delegations
        for (int i = 0; i < 6; ++i) {
            static constexpr std::string_view kClaimWords[] = {"领取报酬", "一键领取", "领取"};
            if (!ctx.wait_click_ocr_any(kClaimWords, ScreenPos::kRight, 1.5, 500).has_value())
                break;
            ctx.wait_pop_up(4.0);
        }

        // 2. Transfer remaining delegations ("转交")
        for (int i = 0; i < 6; ++i) {
            if (!ctx.wait_click_ocr("转交", ScreenPos::kRight, 2.0, 500).has_value())
                break;
            ctx.plus_max();
            if (!ctx.wait_click_feature("to_max_produce_num", ScreenPos::kBottomRight, 3.0, 0.74, 550))
                ctx.click_confirm(3.0);
            ctx.wait_pop_up(3.0);
        }
        ctx.ensure_main();
    }
    return true;
}

bool WorldNavTasks::run_take_delivery(TaskContext& ctx, const JsonVal& cfg) {
    const int max_refresh = std::clamp(static_cast<int>(cfg.get("最大刷新次数").as_int(30)), 1, 500);
    int min_target = 119000;
    if (cfg.get("目标调度券").is_string())
        min_target = std::max(66500, std::atoi(cfg.get("目标调度券").as_string().c_str()));
    else if (cfg.get("最低调度券").is_number())
        min_target = static_cast<int>(cfg.get("最低调度券").as_int(119000));

    if (!ctx.ensure_main())
        return false;
    if (!ctx.to_model_area("武陵", "物资调度"))
        return false;

    ctx.wait_click_ocr("运送委托", ScreenPos::kLeft, 4.0, 550);
    if (!ctx.switch_to_area_delivery_list("武陵"))
        return ctx.ensure_main();

    auto last_refresh_at = std::chrono::steady_clock::now() - std::chrono::seconds(10);

    for (int round = 0; round < max_refresh; ++round) {
        if (!ctx.sleep_ms(0))
            return false;
        ctx.set_stage_banner("抢运送委托 · 第 " + std::to_string(round + 1) + "/" + std::to_string(max_refresh) + " 轮扫描");

        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;

        // Dual verification: high-value wuling_* template OR ceiling-clamped "万" OCR >= min_target
        std::optional<int> target_row_y;
        static constexpr int kCheckTiers[] = {163000, 159000, 119000, 79800, 73100};
        for (int t : kCheckTiers) {
            if (t < min_target)
                continue;
            std::string base_tpl(wuling_ticket_template_for_tier(t));
            MatchHit h = ctx.find_feature_in_frame(fb, base_tpl, ScreenPos::kRight, 0.80, false);
            if (!h.found && ctx.templates().meta(base_tpl + "_dark") != nullptr)
                h = ctx.find_feature_in_frame(fb, base_tpl + "_dark", ScreenPos::kRight, 0.80, false);
            if (h.found) {
                target_row_y = h.box.cy();
                break;
            }
        }

        if (!target_row_y.has_value()) {
            auto lines = ctx.ocr_region(ScreenPos::kRight, false, 0.45);
            for (const auto& ln : lines) {
                int tier = 0;
                if ((ln.text.find("万") != std::string::npos || ln.text.find('w') != std::string::npos) &&
                    parse_wuling_wan_ticket(ln.text, tier) && tier >= min_target) {
                    target_row_y = ln.box.cy();
                    break;
                }
            }
        }

        if (target_row_y.has_value()) {
            double ny = std::clamp(static_cast<double>(*target_row_y) / std::max(1, fb.height), 0.10, 0.90);
            NormBox row_btn_box = box_ltrb(0.76, std::max(0.05, ny - 0.06), 0.98, std::min(0.96, ny + 0.06));
            if (ctx.wait_click_ocr("接取", row_btn_box, 1.5, 500).has_value() ||
                ctx.click_norm(0.90, ny, 500)) {
                ctx.click_confirm(2.0);
                ctx.log_info("成功抢到高价值武陵运送委托！");
            }
        }

        // Respect 5.6s refresh button cooldown
        double since_ref = std::chrono::duration<double>(std::chrono::steady_clock::now() - last_refresh_at).count();
        if (since_ref < 5.6) {
            if (!ctx.sleep_s(5.6 - since_ref))
                return false;
        }
        if (!ctx.wait_click_feature("refresh_order_list", std::nullopt, 3.0, 0.74, 450))
            break;
        last_refresh_at = std::chrono::steady_clock::now();
    }

    return ctx.ensure_main();
}

bool WorldNavTasks::run_farm_related(TaskContext& ctx, const JsonVal& cfg) {
    const bool do_ranch = cfg.get("自动畜牧").as_bool(true);
    const bool do_farm = cfg.get("自动农田").as_bool(true);
    if (!ctx.ensure_main())
        return false;

    auto open_pooling_map = [&](std::string_view stage_zh) -> bool {
        ctx.press_key("f8", 700);
        if (!ctx.wait_click_ocr("能量淤积点", ScreenPos::kLeft, 4.0, 500).has_value())
            return false;
        bool found = false;
        for (int s = 0; s < 5 && !found; ++s) {
            found = ctx.wait_click_ocr(stage_zh, ScreenPos::kRight, 2.0, 500).has_value();
            if (!found)
                ctx.scroll_norm(0.72, 0.55, -3, 400);
        }
        if (!found)
            return false;
        ctx.wait_click_feature("go_gather_view", ScreenPos::kBottomRight, 4.0, 0.74, 700);
        return ctx.wait_feature("map_filter_icon", std::nullopt, 10.0, 0.74).found;
    };

    if (do_ranch) {
        ctx.set_stage_banner("农牧管理 · 祀的画畜牧交互");
        if (open_pooling_map("祀的画")) {
            ctx.zoom_map_out();
            if (ctx.wait_click_feature("ranch", std::nullopt, 4.0, 0.73, 550) ||
                ctx.wait_click_feature("farm_related_icon", std::nullopt, 3.0, 0.73, 550)) {
                static constexpr std::string_view kHarvestWords[] = {"收获", "一键", "领取", "收取"};
                ctx.wait_click_ocr_any(kHarvestWords, ScreenPos::kBottomRight, 3.0, 550);
                ctx.wait_pop_up(4.0);
            }
        }
        ctx.ensure_main();
    }

    if (do_farm) {
        ctx.set_stage_banner("农牧管理 · 武陵城农田一键收种");
        if (open_pooling_map("武陵城")) {
            ctx.zoom_map_out();
            auto farms = ctx.find_features("auto_farmer_on_map", std::nullopt, 0.73, 6, true);
            for (const auto& fm : farms) {
                ctx.click_box(fm.box, 500);
                if (ctx.wait_click_feature("auto_farmer", ScreenPos::kBottomRight, 2.5, 0.74, 550) ||
                    ctx.wait_click_ocr("一键", ScreenPos::kBottomRight, 2.0, 550).has_value()) {
                    ctx.wait_pop_up(3.5);
                }
            }
        }
        ctx.ensure_main();
    }

    return true;
}

bool WorldNavTasks::run_environment_monitoring_photo(TaskContext& ctx,
                                                     const GridNavPlanner& planner,
                                                     WorldLocalizer& localizer,
                                                     const JsonVal& /*cfg*/) {
    auto is_terminal_selected = [&](double left_x) -> bool {
        return ctx.color_percentage(box_ltrb(left_x, 0.145, left_x + 0.07, 0.160),
                                    186, 255, 186, 255, 186, 255, false) >= 0.70;
    };

    auto is_monitoring_page = [&]() -> bool {
        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;
        if (!ctx.find_feature_in_frame(fb, "q", box_ltrb(0.025, 0.12, 0.046, 0.155), 0.72, false).found)
            return false;
        if (!ctx.find_feature_in_frame(fb, "e", box_ltrb(0.450, 0.12, 0.470, 0.155), 0.72, false).found)
            return false;
        if (ctx.color_percentage(box_ltrb(0.046, 0.105, 0.049, 0.167), 0, 90, 130, 240, 130, 240, false) < 0.65)
            return false;
        if (ctx.color_percentage(box_ltrb(0.250, 0.105, 0.253, 0.167), 0, 90, 130, 240, 130, 240, false) < 0.65)
            return false;
        int sel_cnt = (is_terminal_selected(0.06) ? 1 : 0) + (is_terminal_selected(0.27) ? 1 : 0);
        return sel_cnt == 1;
    };

    auto check_camera_open = [&]() -> bool {
        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;
        return ctx.find_feature_in_frame(fb, "esc", box_ltrb(0.90, 0.55, 0.96, 0.61), 0.74, false).found &&
               ctx.find_feature_in_frame(fb, "plus_button", box_ltrb(0.59, 0.90, 0.64, 0.96), 0.74, false).found;
    };

    auto photo_condition_met = [&]() -> bool {
        if (!check_camera_open())
            return false;
        return ctx.find_feature("photo_target_checked", box_ltrb(0.02, 0.655, 0.055, 0.715), 0.74, false).found;
    };

    auto open_camera_and_shoot = [&](std::string_view photo_dir) -> bool {
        ctx.set_stage_banner("环境监测 · 展开工具轮盘并进入拍照模式");
        if (!check_camera_open()) {
            ctx.device().bring_to_front();
            JsonVal hk = ctx.store().get_global_config("Game Hotkey Config");
            std::string r_key = TaskContext::resolve_hotkey(hk, "r");
            ctx.device().key_down(r_key);
            bool wheel_ok = false;
            for (int w = 0; w < 15; ++w) {
                if (ctx.color_percentage(box_ltrb(735.0 / 1920.0, 319.0 / 1080.0, 786.0 / 1920.0, 355.0 / 1080.0),
                                         220, 255, 220, 255, 220, 255, true) >= 0.42) {
                    wheel_ok = true;
                    break;
                }
                ctx.sleep_ms(220);
            }
            if (wheel_ok) {
                ctx.device().move_cursor_smooth(0.50, 0.50, 0.396, 0.312, 300);
                ctx.sleep_ms(350);
            }
            ctx.device().key_up(r_key);
            ctx.sleep_ms(450);
            if (!check_camera_open()) {
                ctx.press_key("r", 500, 150);
            }
        }
        if (!check_camera_open())
            return false;

        // Adjust camera up to 8 steps toward photo_dir
        bool ready = photo_condition_met();
        for (int step = 0; step < 8 && !ready; ++step) {
            double ex = 0.625, ey = 0.45;
            if (photo_dir == "left")  { ex = 0.375; ey = 0.45; }
            if (photo_dir == "up")    { ex = 0.500; ey = 0.325; }
            if (photo_dir == "down")  { ex = 0.500; ey = 0.575; }
            ctx.device().drag_norm_fg(0.50, 0.45, ex, ey, 300);
            for (int w = 0; w < 4 && !ready; ++w) {
                ctx.sleep_ms(250);
                ready = photo_condition_met();
            }
        }
        if (!ready)
            return false;

        // Verify white shutter icon (1612/1920, 851/1080, 1622/1920, 883/1080) & click shutter (0.856, 0.803)
        if (ctx.color_percentage(box_ltrb(1612.0 / 1920.0, 851.0 / 1080.0, 1622.0 / 1920.0, 883.0 / 1080.0),
                                 220, 255, 220, 255, 220, 255, true) < 0.35) {
            return false;
        }
        ctx.click_norm(0.856, 0.803, 900);
        if (!ctx.wait_click_feature("close", box_ltrb(0.94, 0.0, 0.98, 0.08), 8.0, 0.73, 700))
            return false;
        return true;
    };

    std::unordered_set<std::string> completed_keys;
    int succeeded = 0;
    int attempted = 0;

    for (int round = 0; round < 6; ++round) {
        if (!ctx.ensure_main())
            return false;
        if (!ctx.to_model_area("武陵"))
            return false;
        ctx.wait_ui_stable(2.5);
        if (!ctx.wait_click_feature("environment_monitoring_enter", ScreenPos::kRight, 5.0, 0.75, 700))
            break;

        bool page_ok = false;
        for (int w = 0; w < 12; ++w) {
            if (is_monitoring_page()) { page_ok = true; break; }
            ctx.sleep_ms(350);
        }
        if (!page_ok)
            break;

        const ObservationRouteSpec* chosen_spec = nullptr;
        NormBox chosen_action_box{};

        for (double term_left : {0.06, 0.27}) {
            if (!ctx.click_until_color(term_left + 0.035, 0.152,
                                       box_ltrb(term_left, 0.145, term_left + 0.07, 0.160),
                                       186, 255, 186, 255, 186, 255, 0.70, 5)) {
                continue;
            }
            ctx.wait_ui_stable(2.0);
            auto all_titles = ctx.ocr_region(std::nullopt, true, 0.42);
            const int fw = ctx.frame_width();
            const int fh = ctx.frame_height();

            for (int c = 0; c < 3; ++c) {
                const double left = 0.049 + c * 0.304;
                const double right = std::min(left + 0.293, 0.96);
                const NormBox title_nb = box_ltrb(left, 0.285, right, 0.330);
                const NormBox action_nb = box_ltrb(left, 0.850, right, 0.925);
                const NormBox sample_nb = box_ltrb(left + (right - left) * 0.36, 0.850 + 0.075 * 0.20,
                                                   left + (right - left) * 0.61, 0.850 + 0.075 * 0.80);

                const bool is_yellow = ctx.color_percentage(sample_nb, 210, 255, 200, 255, 0, 90, false) >= 0.85;
                const bool is_white = !is_yellow &&
                                      ctx.color_percentage(sample_nb, 220, 255, 220, 255, 220, 255, false) >= 0.85;
                if (!is_yellow && !is_white)
                    continue;

                RectI title_px = title_nb.to_pixels(fw, fh);
                std::string card_title;
                int best_y = 1 << 29;
                for (const auto& t : all_titles) {
                    if (t.box.cx() >= title_px.x && t.box.cx() < title_px.right() &&
                        t.box.cy() >= title_px.y && t.box.cy() < title_px.bottom()) {
                        if (t.box.y < best_y) {
                            best_y = t.box.y;
                            card_title = t.text;
                        }
                    }
                }
                std::string key = match_observation_key(card_title);
                if (key.empty() || completed_keys.find(key) != completed_keys.end())
                    continue;

                chosen_spec = find_observation_spec(key);
                chosen_action_box = action_nb;
                if (is_yellow)
                    ctx.click_box(action_nb.to_pixels(fw, fh), 650);
                break;
            }
            if (chosen_spec)
                break;
        }

        if (!chosen_spec)
            break;

        ++attempted;
        completed_keys.insert(std::string(chosen_spec->key));

        // Click white "前往" action button -> enter task detail -> open observation map
        ctx.click_box(chosen_action_box.to_pixels(ctx.frame_width(), ctx.frame_height()), 800);
        if (ctx.find_feature("skip_dialog_cancel", box_ltrb(0.93, 0.89, 0.97, 0.95), 0.74, true).found) {
            ctx.wait_click_feature("one_task_to_map", ScreenPos::kBottomRight, 4.0, 0.75, 700);
        } else {
            ctx.wait_click_feature("transfer_go", box_ltrb(0.81, 0.89, 0.98, 0.95), 4.0, 0.74, 700);
        }

        bool transfer_ok = false;
        if (chosen_spec->transfer_kind == ObsTransferKind::QuickDelegate) {
            transfer_ok = ctx.to_near_transfer_point(false) && ctx.wait_for_transfer_arrival(90.0);
        } else if (chosen_spec->transfer_kind == ObsTransferKind::MapTopLeft) {
            transfer_ok = ctx.clear_icon_in_map() && ctx.zoom_map_out() &&
                          ctx.wait_click_feature("transfer_point", box_ltrb(0.05, 0.02, 0.50, 0.50), 5.0, 0.70, 500) &&
                          ctx.wait_click_transfer_go() && ctx.wait_for_transfer_arrival(90.0);
        } else if (chosen_spec->transfer_kind == ObsTransferKind::MapBottomRight) {
            transfer_ok = ctx.clear_icon_in_map() && ctx.zoom_map_out() &&
                          ctx.wait_click_feature("transfer_point", box_ltrb(0.50, 0.50, 1.00, 1.00), 5.0, 0.70, 500) &&
                          ctx.wait_click_transfer_go() && ctx.wait_for_transfer_arrival(90.0);
        } else {
            ctx.ensure_main();
            ctx.press_key("f8", 700);
            ctx.wait_click_ocr("能量淤积点", ScreenPos::kLeft, 4.0, 500);
            ctx.wait_click_ocr("首墩", ScreenPos::kRight, 3.0, 500);
            ctx.wait_click_feature("go_gather_view", ScreenPos::kBottomRight, 4.0, 0.74, 700);
            transfer_ok = ctx.clear_icon_in_map() && ctx.zoom_map_out() &&
                          ctx.wait_click_feature("transfer_point", box_ltrb(0.77, 0.23, 0.89, 0.36), 5.0, 0.70, 500) &&
                          ctx.wait_click_transfer_go() && ctx.wait_for_transfer_arrival(90.0);
        }

        if (!transfer_ok)
            continue;
        localizer.invalidate();

        // Execute pre-steps and/or 3D grid navigation
        bool route_ok = true;
        for (int si = 0; si < chosen_spec->pre_step_count; ++si) {
            const auto& st = chosen_spec->pre_steps[static_cast<std::size_t>(si)];
            if (!ctx.hold_key_ms(st.key, st.duration_ms, st.sprint)) {
                route_ok = false;
                break;
            }
        }
        if (route_ok && chosen_spec->has_grid_goal) {
            route_ok = GridNavigationRunner::navigate_grid_to(ctx, planner, localizer, "map02",
                                                              chosen_spec->goal_x, chosen_spec->goal_z, 3.5);
        }
        if (route_ok && open_camera_and_shoot(chosen_spec->photo_dir)) {
            ++succeeded;
            ctx.log_info("环境监测拍照成功: " + std::string(chosen_spec->zh_cn));
        }
    }

    ctx.ensure_main();
    return (attempted == 0) || (succeeded > 0);
}

bool WorldNavTasks::run_delivery_task(TaskContext& ctx,
                                      const GridNavPlanner& planner,
                                      WorldLocalizer& localizer,
                                      const JsonVal& cfg,
                                      std::string_view account_id,
                                      bool is_daily) {
    // Load NPC & departure coordinates from okef.pak data/delivery_area.json
    struct NpcCoord {
        std::string name;
        std::string loc_group;
        bool has_xyz{false};
        double x{0.0}, y{0.0}, z{0.0};
    };
    std::vector<NpcCoord> npcs;
    std::unordered_map<std::string, std::array<double, 3>> loc_anchors;

    if (PakView pv = ctx.pak().find("data/delivery_area.json"); pv.valid()) {
        JsonVal da = JsonVal::parse_or_null(pv.as_string());
        ctx.pak().evict_cached("data/delivery_area.json");
        const JsonVal& wl = da.get("delivery_area_config").get("武陵");
        for (const auto& loc : wl.get("delivery_locations").as_array()) {
            std::string nm = loc.get("name").as_string();
            const JsonVal& c = loc.get("coordinate");
            if (!nm.empty() && c.is_object())
                loc_anchors[nm] = {c.get("x").as_number(), c.get("y").as_number(), c.get("z").as_number()};
        }
        const JsonVal& by_loc = wl.get("delivery_targets_by_location");
        if (by_loc.is_object()) {
            for (const auto& [loc_nm, arr] : by_loc.as_object()) {
                for (const auto& item : arr.as_array()) {
                    NpcCoord nc;
                    nc.name = item.get("name").as_string();
                    nc.loc_group = loc_nm;
                    const JsonVal& c = item.get("coordinate");
                    if (c.is_object() && c.get("x").is_number() && c.get("z").is_number()) {
                        nc.has_xyz = true;
                        nc.x = c.get("x").as_number();
                        nc.y = c.get("y").as_number();
                        nc.z = c.get("z").as_number();
                    }
                    if (!nc.name.empty())
                        npcs.push_back(std::move(nc));
                }
            }
        }
    }

    auto execute_one_account = [&]() -> bool {
        if (!ctx.ensure_main())
            return false;
        if (!ctx.to_model_area("武陵", "物资调度"))
            return false;
        ctx.wait_click_ocr("运送委托", ScreenPos::kLeft, 4.0, 550);
        ctx.switch_to_area_delivery_list("武陵");

        // Accept or locate active delegation
        static constexpr std::string_view kAcceptOrGo[] = {"追踪", "前往", "接取"};
        ctx.wait_click_ocr_any(kAcceptOrGo, ScreenPos::kRight, 3.0, 550);

        // Identify target NPC name from mission/delegation panel
        const NpcCoord* target_npc = nullptr;
        auto screen_lines = ctx.ocr_region(std::nullopt, true, 0.42);
        for (const auto& ln : screen_lines) {
            for (const auto& nc : npcs) {
                if (ln.text.find(nc.name) != std::string::npos) {
                    target_npc = &nc;
                    break;
                }
            }
            if (target_npc)
                break;
        }

        ctx.ensure_main();
        static constexpr std::string_view kLocNames[] = {"试验园区", "武陵城"};
        std::string detected_loc;
        if (!ctx.task_to_transfer_point(kLocNames, &detected_loc))
            return ctx.ensure_main();

        std::string anchor_key = !detected_loc.empty() ? detected_loc : (target_npc ? target_npc->loc_group : "武陵城");
        for (const auto& [lk, xyz] : loc_anchors) {
            if (anchor_key.find(lk) != std::string::npos) {
                localizer.set_transfer_anchor("map02", xyz[0], xyz[1], xyz[2]);
                break;
            }
        }

        const bool zipline_only = cfg.get("导航方式").as_string().find("滑索") != std::string::npos;
        if (!zipline_only && target_npc && target_npc->has_xyz) {
            GridNavigationRunner::navigate_grid_to(ctx, planner, localizer, "map02",
                                                   target_npc->x, target_npc->z, 4.0);
        } else {
            // Zipline + secondary objective direction dot guidance
            for (int hop = 0; hop < 10; ++hop) {
                if (ctx.find_feature("receive_good", std::nullopt, 0.75, true).found)
                    break;
                if (!ZipLineRunner::try_board_and_ride_zipline(ctx)) {
                    static constexpr std::string_view kObjDots[] = {
                        "secondary_objective_direction_dot",
                        "secondary_objective_direction_dot_light",
                        "move_to_the_target",
                    };
                    if (auto dot = ctx.wait_feature_any(kObjDots, std::nullopt, 0.6, 0.72); dot.found)
                        ctx.align_x_to_center(dot.box.cx());
                    ctx.hold_key_ms("w", 900, true);
                }
            }
        }

        // Submit package to NPC and verify positive delivery completion evidence
        ctx.press_key("f", 700);
        ctx.wait_click_feature("receive_good", std::nullopt, 4.0, 0.74, 600);
        ctx.skip_dialog(25.0);
        bool delivered = ctx.wait_feature("delivery_success_check", std::nullopt, 5.0, 0.74).found ||
                         ctx.wait_pop_up(5.0);
        if (delivered)
            ctx.log_info("运送委托交付确认完成");
        return ctx.ensure_main();
    };

    const bool multi_acc = !is_daily && account_id.empty() && cfg.get("多账户模式").as_bool(false);
    if (!multi_acc)
        return execute_one_account();

    auto accounts = ctx.store().list_accounts();
    std::string prev_user;
    for (const auto& acc : accounts) {
        if (acc.username.empty())
            continue;
        if (!LoginFlow::login_flow(ctx, acc.username, prev_user))
            continue;
        prev_user = acc.username;
        execute_one_account();
    }
    return true;
}

} // namespace okef
