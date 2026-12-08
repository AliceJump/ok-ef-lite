#include "task_engine.h"
#include "batch1_tasks.h"
#include "combat_suite.h"
#include "world_nav_tasks.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <malloc.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <queue>

namespace okef {

namespace {

std::string now_time_string() {
    std::time_t t = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &t);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec);
    return buf;
}

void append_log_line(const std::filesystem::path& path, std::string_view line) noexcept {
    if (path.empty() || line.empty())
        return;
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(h, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    CloseHandle(h);
}

std::vector<std::string> split_tokens(std::string_view s, char delim) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        auto pos = s.find(delim, start);
        std::string_view tok = (pos == std::string_view::npos) ? s.substr(start) : s.substr(start, pos - start);
        while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t')) tok.remove_prefix(1);
        while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t')) tok.remove_suffix(1);
        if (!tok.empty())
            out.emplace_back(tok);
        if (pos == std::string_view::npos)
            break;
        start = pos + 1;
    }
    return out;
}

#pragma pack(push, 1)
struct EfGridHeader {
    char magic[4]; // "OEFG" (zlib) or "OEFL" (1-byte prop0 + lzma1)
    std::uint32_t width;
    std::uint32_t height;
    float origin_x;
    float origin_z;
    float resolution;
    std::uint32_t raw_size;
    std::uint32_t comp_size;
};
#pragma pack(pop)

constexpr int kNavPageShift = 12;
constexpr int kNavPageSize = 1 << kNavPageShift; // 4096 cells per sparse page (36 KB)
constexpr int kNavPageMask = kNavPageSize - 1;

struct NavPage {
    float g[kNavPageSize];
    int parent[kNavPageSize];
    std::uint8_t closed[kNavPageSize];

    NavPage() noexcept {
        std::fill_n(g, kNavPageSize, 1e30f);
        std::fill_n(parent, kNavPageSize, -1);
        std::memset(closed, 0, kNavPageSize);
    }
};

} // namespace

bool GridNavPlanner::init(const PakArchive& pak) {
    pak_ = &pak;
    grids_.clear();
    for (std::string_view path : pak.list_paths("nav/")) {
        if (!path.ends_with(".efgrid"))
            continue;
        PakView pv = pak.find(path);
        if (!pv.valid() || pv.size < sizeof(EfGridHeader)) {
            pak.evict_cached(path);
            continue;
        }
        EfGridHeader hdr{};
        std::memcpy(&hdr, pv.data, sizeof(hdr));
        const bool is_zlib = (std::memcmp(hdr.magic, "OEFG", 4) == 0);
        const bool is_lzma = (std::memcmp(hdr.magic, "OEFL", 4) == 0);
        const bool valid = (is_zlib || is_lzma) && hdr.width > 0 && hdr.height > 0 &&
                           (sizeof(EfGridHeader) + hdr.comp_size <= pv.size) &&
                           (hdr.raw_size >= static_cast<std::uint64_t>(hdr.width) * hdr.height);
        pak.evict_cached(path);
        if (!valid)
            continue;

        GridMapMeta gm;
        std::string stem(path.substr(4, path.size() - 4 - 7));
        gm.name = stem;
        gm.pak_path = std::string(path);
        gm.width = static_cast<int>(hdr.width);
        gm.height = static_cast<int>(hdr.height);
        gm.origin_x = hdr.origin_x;
        gm.origin_z = hdr.origin_z;
        gm.cell_size = hdr.resolution > 1e-4f ? hdr.resolution : 1.0f;
        gm.raw_size = hdr.raw_size;
        gm.comp_size = hdr.comp_size;
        gm.is_lzma = is_lzma;
        grids_[stem] = std::move(gm);
    }
    return !grids_.empty();
}

std::vector<std::string> GridNavPlanner::available_maps() const {
    std::vector<std::string> out;
    out.reserve(grids_.size());
    for (const auto& [k, _] : grids_)
        out.push_back(k);
    std::sort(out.begin(), out.end());
    return out;
}

NavPlanResult GridNavPlanner::plan_path(std::string_view map_id, double start_x, double start_z,
                                        double goal_x, double goal_z, const JsonVal& nav_cfg,
                                        const std::vector<ZiplineNode>& ziplines) const {
    NavPlanResult res;
    if (!pak_ || grids_.empty()) {
        res.message = "未加载任何网格地图资源";
        return res;
    }

    struct ScopeTrimGuard {
        ~ScopeTrimGuard() noexcept { _heapmin(); }
    } trim_guard;

    const GridMapMeta* gm = nullptr;
    if (!map_id.empty()) {
        auto it = grids_.find(std::string(map_id));
        if (it == grids_.end())
            it = grids_.find(std::string(map_id) + "_4");
        if (it != grids_.end())
            gm = &it->second;
    }
    if (!gm) {
        auto it = grids_.find("map01_4");
        gm = (it != grids_.end()) ? &it->second : &grids_.begin()->second;
    }
    res.map_id = gm->name;

    PakView pv = pak_->find(gm->pak_path);
    if (!pv.valid() || pv.size < sizeof(EfGridHeader) + gm->comp_size) {
        res.message = "地图网格资源读取失败";
        return res;
    }

    std::vector<std::uint8_t> cells;
    bool ok_cells = false;
    const std::uint8_t* comp_ptr = pv.data + sizeof(EfGridHeader);
    if (gm->is_lzma) {
        if (gm->comp_size >= 2)
            ok_cells = lzma1_decompress(comp_ptr[0], comp_ptr + 1, gm->comp_size - 1u, cells, gm->raw_size);
    } else {
        ok_cells = zlib_decompress(comp_ptr, gm->comp_size, cells, gm->raw_size);
    }
    pak_->evict_cached(gm->pak_path);
    if (!ok_cells || cells.size() < static_cast<std::size_t>(gm->width) * gm->height) {
        res.message = "地图网格解压校验失败";
        return res;
    }

    const bool allow_unknown = nav_cfg.get("允许穿越未知格").as_bool(false);
    const double risk_cost = std::max(1.0, nav_cfg.get("未知格风险代价").as_number(5.0));
    const int max_expand = std::clamp(static_cast<int>(nav_cfg.get("搜索节点上限").as_int(400000)), 1000, 1000000);
    const double simplify_tol = std::max(0.2, nav_cfg.get("航点简化容差(米)").as_number(2.0));
    const bool use_zip = nav_cfg.get("使用滑索路径").as_bool(true);
    const bool use_shared_zip = nav_cfg.get("使用共享滑索").as_bool(false);

    auto world_to_cell = [&](double wx, double wz) -> std::pair<int, int> {
        int cx = std::clamp(static_cast<int>(std::llround((wx - gm->origin_x) / gm->cell_size)), 0, gm->width - 1);
        int cz = std::clamp(static_cast<int>(std::llround((wz - gm->origin_z) / gm->cell_size)), 0, gm->height - 1);
        return {cx, cz};
    };
    auto cell_to_world = [&](int cx, int cz) -> std::pair<double, double> {
        return {gm->origin_x + cx * gm->cell_size, gm->origin_z + cz * gm->cell_size};
    };
    auto is_passable = [&](int cx, int cz, double& step_mult) -> bool {
        if (cx < 0 || cz < 0 || cx >= gm->width || cz >= gm->height)
            return false;
        std::uint8_t v = cells[static_cast<std::size_t>(cz) * gm->width + cx];
        if (v == 1 || v == 255) {
            step_mult = 1.0;
            return true;
        }
        if (v == 0 && allow_unknown) {
            step_mult = risk_cost;
            return true;
        }
        return false;
    };

    auto [sx, sz] = world_to_cell(start_x, start_z);
    auto [gx, gz] = world_to_cell(goal_x, goal_z);

    auto snap_passable = [&](int& cx, int& cz) {
        double dummy = 1.0;
        if (is_passable(cx, cz, dummy))
            return;
        for (int r = 1; r <= 16; ++r) {
            for (int dz = -r; dz <= r; ++dz) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (is_passable(cx + dx, cz + dz, dummy)) {
                        cx += dx;
                        cz += dz;
                        return;
                    }
                }
            }
        }
    };
    snap_passable(sx, sz);
    snap_passable(gx, gz);

    const int total = gm->width * gm->height;
    const std::size_t num_pages = static_cast<std::size_t>((total + kNavPageSize - 1) >> kNavPageShift);
    std::vector<std::unique_ptr<NavPage>> pages(num_pages);
    auto page_mut = [&](int idx) -> NavPage& {
        auto& p = pages[static_cast<std::size_t>(idx >> kNavPageShift)];
        if (!p)
            p = std::make_unique<NavPage>();
        return *p;
    };
    auto is_closed = [&](int idx) noexcept -> bool {
        const auto& p = pages[static_cast<std::size_t>(idx >> kNavPageShift)];
        return p && p->closed[idx & kNavPageMask] != 0;
    };
    auto get_g = [&](int idx) noexcept -> float {
        const auto& p = pages[static_cast<std::size_t>(idx >> kNavPageShift)];
        return p ? p->g[idx & kNavPageMask] : 1e30f;
    };
    auto get_parent = [&](int idx) noexcept -> int {
        const auto& p = pages[static_cast<std::size_t>(idx >> kNavPageShift)];
        return p ? p->parent[idx & kNavPageMask] : -1;
    };

    struct PQItem {
        float f;
        int idx;
        bool operator>(const PQItem& o) const noexcept { return f > o.f; }
    };
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> open;

    const int start_idx = sz * gm->width + sx;
    const int goal_idx = gz * gm->width + gx;
    auto heuristic = [&](int cx, int cz) -> float {
        return static_cast<float>(std::hypot(cx - gx, cz - gz) * gm->cell_size);
    };

    page_mut(start_idx).g[start_idx & kNavPageMask] = 0.0f;
    open.push({heuristic(sx, sz), start_idx});

    std::unordered_map<int, std::vector<int>> zip_edges;
    if (use_zip && !ziplines.empty()) {
        std::vector<std::pair<int, const ZiplineNode*>> valid_z;
        for (const auto& z : ziplines) {
            if (z.is_shared && !use_shared_zip)
                continue;
            auto [zx, zz] = world_to_cell(z.x, z.z);
            valid_z.push_back({zz * gm->width + zx, &z});
        }
        for (std::size_t i = 0; i < valid_z.size(); ++i) {
            for (std::size_t j = i + 1; j < valid_z.size(); ++j) {
                double d = std::hypot(valid_z[i].second->x - valid_z[j].second->x,
                                      valid_z[i].second->z - valid_z[j].second->z);
                double lim = std::max(valid_z[i].second->max_range_m, valid_z[j].second->max_range_m);
                if (d <= lim) {
                    zip_edges[valid_z[i].first].push_back(valid_z[j].first);
                    zip_edges[valid_z[j].first].push_back(valid_z[i].first);
                }
            }
        }
    }

    static constexpr int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static constexpr int kDz[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    static constexpr float kStep[8] = {1.f, 1.f, 1.f, 1.f, 1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f};

    bool reached = false;
    while (!open.empty() && res.expanded_nodes < max_expand) {
        PQItem cur = open.top();
        open.pop();
        NavPage& cpage = page_mut(cur.idx);
        const int coff = cur.idx & kNavPageMask;
        if (cpage.closed[coff])
            continue;
        cpage.closed[coff] = 1;
        const float cur_g = cpage.g[coff];
        res.expanded_nodes++;

        if (cur.idx == goal_idx) {
            reached = true;
            break;
        }
        const int cx = cur.idx % gm->width;
        const int cz = cur.idx / gm->width;

        for (int dir = 0; dir < 8; ++dir) {
            int nx = cx + kDx[dir], nz = cz + kDz[dir];
            double mult = 1.0;
            if (!is_passable(nx, nz, mult))
                continue;
            int nidx = nz * gm->width + nx;
            if (is_closed(nidx))
                continue;
            double wall_pen = 0.0;
            double dummy = 1.0;
            if (!is_passable(nx + 1, nz, dummy) || !is_passable(nx - 1, nz, dummy) ||
                !is_passable(nx, nz + 1, dummy) || !is_passable(nx, nz - 1, dummy)) {
                wall_pen = 0.75;
            }
            float tentative = cur_g + static_cast<float>((kStep[dir] * mult + wall_pen) * gm->cell_size);
            if (tentative < get_g(nidx)) {
                NavPage& npage = page_mut(nidx);
                const int noff = nidx & kNavPageMask;
                npage.g[noff] = tentative;
                npage.parent[noff] = cur.idx;
                open.push({tentative + heuristic(nx, nz), nidx});
            }
        }

        if (auto zit = zip_edges.find(cur.idx); zit != zip_edges.end()) {
            for (int nidx : zit->second) {
                if (is_closed(nidx))
                    continue;
                int nx = nidx % gm->width, nz = nidx / gm->width;
                float dist_m = static_cast<float>(std::hypot(nx - cx, nz - cz) * gm->cell_size);
                float tentative = cur_g + dist_m * 0.28f;
                if (tentative < get_g(nidx)) {
                    NavPage& npage = page_mut(nidx);
                    const int noff = nidx & kNavPageMask;
                    npage.g[noff] = tentative;
                    npage.parent[noff] = cur.idx;
                    open.push({tentative + heuristic(nx, nz), nidx});
                }
            }
        }
    }

    if (!reached) {
        res.message = (res.expanded_nodes >= max_expand) ? "A* 搜索节点达到上限" : "目标不可达（可检查「允许穿越未知格」）";
        return res;
    }

    std::vector<WorldPoint2D> raw_pts;
    for (int cur = goal_idx; cur >= 0; cur = get_parent(cur)) {
        int cx = cur % gm->width, cz = cur / gm->width;
        auto [wx, wz] = cell_to_world(cx, cz);
        bool is_zip = false;
        const int par = get_parent(cur);
        if (par >= 0) {
            int px = par % gm->width, pz = par / gm->width;
            if (std::abs(cx - px) > 2 || std::abs(cz - pz) > 2)
                is_zip = true;
        }
        double d1 = 1.0;
        bool narrow = (!is_passable(cx + 1, cz, d1) && !is_passable(cx - 1, cz, d1)) ||
                      (!is_passable(cx, cz + 1, d1) && !is_passable(cx, cz - 1, d1));
        raw_pts.push_back({wx, wz, is_zip, narrow});
        if (cur == start_idx)
            break;
    }
    std::reverse(raw_pts.begin(), raw_pts.end());

    if (!raw_pts.empty()) {
        res.waypoints.push_back(raw_pts.front());
        for (std::size_t i = 1; i + 1 < raw_pts.size(); ++i) {
            const auto& prev = res.waypoints.back();
            const auto& cur = raw_pts[i];
            const auto& nxt = raw_pts[i + 1];
            if (cur.via_zipline || cur.narrow_stop) {
                res.waypoints.push_back(cur);
                continue;
            }
            double dx = nxt.x - prev.x, dz = nxt.z - prev.z;
            double len = std::hypot(dx, dz);
            double perp = (len > 1e-6) ? std::abs(dx * (prev.z - cur.z) - (prev.x - cur.x) * dz) / len : 0.0;
            if (perp >= simplify_tol)
                res.waypoints.push_back(cur);
        }
        if (raw_pts.size() > 1)
            res.waypoints.push_back(raw_pts.back());
    }

    res.ok = true;
    res.total_cost_m = get_g(goal_idx);
    res.message = "规划成功 (" + std::to_string(res.waypoints.size()) + " 航点)";
    return res;
}

bool CombatScheduler::init(const PakArchive& pak) {
    char_skills_.clear();
    if (PakView pv = pak.find("data/character_skills_summary.json"); pv.valid()) {
        JsonVal j = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/character_skills_summary.json");
        if (j.is_object()) {
            int rank = 0;
            for (const auto& [cid, obj] : j.as_object()) {
                CharSkillMeta m;
                m.id = cid;
                m.skill_cost = obj.get("battle_skill_cost").as_number(1.0);
                m.combo_cd = obj.get("combo_cooldown").as_number(12.0);
                m.damage_weight = 1.4 - 0.01 * (rank++ % 15);
                char_skills_[cid] = std::move(m);
            }
        }
    }
    return true;
}

void CombatScheduler::reset() {
    seq_cursor_ = 0;
    history_.clear();
}

CombatDecisionSnapshot CombatScheduler::decide_next(const CombatHudSnapshot& hud, const JsonVal& battle_cfg,
                                                    bool battle_end_yolo) {
    CombatDecisionSnapshot snap;
    snap.hud = hud;
    snap.mode = battle_cfg.get("战斗模式").is_string() ? battle_cfg.get("战斗模式").as_string() : "伤害优先排轴";
    snap.battle_ended = battle_end_yolo;

    if (battle_end_yolo) {
        snap.chosen_action = "battle_end";
        snap.reason = "YOLOv8 检测到结算标志 battle_end";
    } else if (battle_cfg.get("启用实时条件").as_bool(false) && battle_cfg.get("实时条件序列").is_array() &&
               !battle_cfg.get("实时条件序列").as_array().empty()) {
        FixedCondProbe probe;
        for (int i = 0; i < 4; ++i) probe.ult[i] = hud.ult_ready[i];
        probe.link = hud.link_ready;
        probe.skill = hud.skill_points;
        JsonVal ast = RotationAst::normalize(battle_cfg.get("实时条件序列"));
        auto actions = RotationAst::eval_actions(ast, probe);
        if (!actions.empty()) {
            snap.chosen_action = actions.front();
            snap.reason = "实时条件 AST 命中 (" + std::to_string(actions.size()) + " 动作就绪)";
        } else {
            snap.chosen_action = "normal_0.5";
            snap.reason = "实时条件未满足，维持普攻积攒技力";
        }
    } else if (battle_cfg.get("启用排轴").as_bool(false) && !battle_cfg.get("排轴序列").as_string().empty()) {
        auto seq = split_tokens(battle_cfg.get("排轴序列").as_string(), ',');
        if (!seq.empty()) {
            snap.chosen_action = seq[seq_cursor_ % seq.size()];
            snap.reason = "固定排轴序列 #" + std::to_string((seq_cursor_ % seq.size()) + 1);
            seq_cursor_++;
        }
    } else {
        const double min_sp = battle_cfg.get("启动技能点数").as_number(2.0);
        int ready_ult = -1;
        for (int i = 0; i < 4; ++i) {
            if (hud.ult_ready[i]) {
                ready_ult = i + 1;
                break;
            }
        }
        if (hud.link_ready && (battle_cfg.get("立即释放连携技").as_bool(true) || hud.pulse_active)) {
            snap.chosen_action = "e";
            snap.reason = "连携脉冲窗口激活 -> 立即释放连携技 [E]";
        } else if (ready_ult > 0 && battle_cfg.get("立即释放终结技").as_bool(true)) {
            snap.chosen_action = "ult_" + std::to_string(ready_ult);
            snap.reason = "干员 #" + std::to_string(ready_ult) + " 终结技充能完毕";
        } else if (hud.skill_points >= min_sp - 0.005) {
            std::vector<std::string> allow;
            for (const auto& item : battle_cfg.get("技能释放").as_array()) {
                if (item.is_string())
                    allow.push_back(item.as_string());
            }
            if (allow.empty())
                allow = {"1", "2", "3"};
            snap.chosen_action = allow[seq_cursor_ % allow.size()];
            seq_cursor_++;
            char rbuf[96]{};
            std::snprintf(rbuf, sizeof(rbuf), "技力 %.2f ≥ %.1f (%s) -> 释放战技 [%s]",
                          hud.skill_points, min_sp, snap.mode.c_str(), snap.chosen_action.c_str());
            snap.reason = rbuf;
        } else {
            snap.chosen_action = "normal_0.6";
            char rbuf[96]{};
            std::snprintf(rbuf, sizeof(rbuf), "技力 %.2f < %.1f -> 普攻连段回复技力", hud.skill_points, min_sp);
            snap.reason = rbuf;
        }
    }

    if (history_.size() >= 12)
        history_.pop_front();
    history_.push_back(now_time_string() + "  " + snap.chosen_action + " · " + snap.reason);
    snap.recent_actions.assign(history_.begin(), history_.end());
    return snap;
}

TaskEngine::TaskEngine(const PakArchive& pak, AppConfigStore& store, Win32Device& device)
    : pak_(pak),
      store_(store),
      device_(device),
      localizer_(std::make_unique<WorldLocalizer>()),
      item_nav_(std::make_unique<ItemNavigatorState>()) {}

TaskEngine::~TaskEngine() {
    quit_triggers_.store(true, std::memory_order_release);
    stop();
    if (trigger_thread_.joinable())
        trigger_thread_.join();
}

bool TaskEngine::init(const std::filesystem::path& app_root, std::string* err) {
    app_root_ = app_root;
    std::error_code ec;
    std::filesystem::create_directories(app_root_ / "logs", ec);
    std::filesystem::create_directories(app_root_ / "scripts", ec);
    std::filesystem::create_directories(app_root_ / "plugins", ec);
    log_file_path_ = app_root_ / "logs" / "ok-ef-lite.log";

    if (!templates_.init(pak_)) {
        if (err) *err = "模板库初始化失败";
        return false;
    }
    ocr_.configure(app_root_ / "models", &pak_);
    yolo_.configure(app_root_ / "models");
    nav_.init(pak_);
    combat_.init(pak_);

    if (list_scripts().empty()) {
        create_sample_script("daily_quick_patrol", nullptr);
    }

    plugins_.clear();
    for (const auto& de : std::filesystem::directory_iterator(app_root_ / "plugins", ec)) {
        if (de.is_regular_file() && de.path().extension() == L".json") {
            std::string perr;
            import_plugin_manifest(de.path(), &perr);
        }
    }

    quit_triggers_.store(false, std::memory_order_release);

    log("INFO", "Engine", "OK-EF Lite 原生战术引擎就绪 · 模板 " + std::to_string(templates_.names().size()) +
                           " 项 · 地图网格 " + std::to_string(nav_.available_maps().size()) + " 张");
    return true;
}

void TaskEngine::log(std::string_view level, std::string_view src, std::string_view msg) {
    LogEntry entry{now_time_string(), std::string(level), std::string(src), std::string(msg)};
    std::lock_guard<std::mutex> lock(log_mutex_);
    if (logs_.size() >= 250)
        logs_.pop_front();
    logs_.push_back(entry);

    if (!log_file_path_.empty()) {
        std::string line;
        line.reserve(entry.timestamp.size() + entry.level.size() + entry.source.size() + entry.message.size() + 8);
        line += entry.timestamp;
        line += " [";
        line += entry.level;
        line += "] ";
        line += entry.source;
        line += ": ";
        line += entry.message;
        line.push_back('\n');
        append_log_line(log_file_path_, line);
    }
}

std::vector<LogEntry> TaskEngine::recent_logs(std::size_t max_count) const {
    std::lock_guard<std::mutex> lock(log_mutex_);
    std::vector<LogEntry> out;
    std::size_t start = logs_.size() > max_count ? logs_.size() - max_count : 0;
    for (std::size_t i = start; i < logs_.size(); ++i)
        out.push_back(logs_[i]);
    return out;
}

void TaskEngine::clear_logs() {
    std::lock_guard<std::mutex> lock(log_mutex_);
    logs_.clear();
}

std::string TaskEngine::active_task_name() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return active_task_;
}

std::string TaskEngine::active_stage_detail() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return active_stage_;
}

CombatDecisionSnapshot TaskEngine::latest_combat_decision() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return latest_combat_;
}

OverlayFrameState TaskEngine::latest_overlay_state() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return latest_overlay_;
}

FrameBuffer TaskEngine::latest_captured_frame() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return latest_frame_;
}

JsonVal TaskEngine::latest_detected_boxes_json() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    JsonVal arr = JsonVal::array();
    for (const auto& b : latest_overlay_.boxes) {
        JsonVal o = JsonVal::object();
        o.set("label", JsonVal(b.label));
        o.set("x", JsonVal(b.rect.x));
        o.set("y", JsonVal(b.rect.y));
        o.set("w", JsonVal(b.rect.w));
        o.set("h", JsonVal(b.rect.h));
        arr.push_back(std::move(o));
    }
    return arr;
}

bool TaskEngine::start_daily() {
    return start_task("DailyTask");
}

bool TaskEngine::start_task(std::string_view class_or_name) {
    RunStatus cur = status_.load(std::memory_order_acquire);
    if (cur == RunStatus::Running || cur == RunStatus::Paused) {
        log("WARN", "Scheduler", "已有任务正在执行，请先停止当前任务");
        return false;
    }
    if (worker_thread_.joinable())
        worker_thread_.join();

    const TaskSchema* ts = store_.find_task(class_or_name);
    std::string target = ts ? ts->class_name : std::string(class_or_name);

    stop_flag_.store(false, std::memory_order_release);
    status_.store(RunStatus::Running, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_task_ = ts ? ts->name : target;
        active_stage_ = "初始化运行上下文";
    }
    worker_thread_ = std::thread(&TaskEngine::worker_main, this, target);
    return true;
}

void TaskEngine::toggle_pause() {
    RunStatus cur = status_.load(std::memory_order_acquire);
    if (cur == RunStatus::Running) {
        status_.store(RunStatus::Paused, std::memory_order_release);
        log("INFO", "Scheduler", "任务已暂停");
    } else if (cur == RunStatus::Paused) {
        status_.store(RunStatus::Running, std::memory_order_release);
        log("INFO", "Scheduler", "任务已恢复运行");
    }
}

void TaskEngine::stop() {
    RunStatus cur = status_.load(std::memory_order_acquire);
    if (cur != RunStatus::Idle) {
        status_.store(RunStatus::Stopping, std::memory_order_release);
        stop_flag_.store(true, std::memory_order_release);
    }
    if (worker_thread_.joinable())
        worker_thread_.join();
    status_.store(RunStatus::Idle, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_task_.clear();
        active_stage_.clear();
        latest_overlay_.active = false;
        latest_overlay_.has_arrow = false;
        latest_overlay_.boxes.clear();
    }
}

bool TaskEngine::wait_or_abort(int ms) {
    int elapsed = 0;
    while (elapsed < ms) {
        if (stop_flag_.load(std::memory_order_acquire))
            return false;
        while (status_.load(std::memory_order_acquire) == RunStatus::Paused) {
            if (stop_flag_.load(std::memory_order_acquire))
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        int step = std::min(50, ms - elapsed);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        elapsed += step;
    }
    return !stop_flag_.load(std::memory_order_acquire);
}

void TaskEngine::worker_main(std::string task_class) {
    JsonVal basic = store_.get_global_config("Basic Options");
    std::string cap = basic.get("截图方式").as_string();
    if (cap.find("BitBlt") != std::string::npos)
        device_.set_capture_backend(CaptureBackend::BitBlt);
    else if (cap.find("PrintWindow") != std::string::npos)
        device_.set_capture_backend(CaptureBackend::PrintWindow);
    else
        device_.set_capture_backend(CaptureBackend::Wgc);

    std::string inter = basic.get("后台交互模式").as_string();
    device_.set_interaction_backend(inter.find("SendInput") != std::string::npos ? InteractionBackend::SendInputFg
                                                                                 : InteractionBackend::PostMessageBg);
    device_.set_uid_mask_enabled(basic.get("遮挡左下角UID").as_bool(true));

    log("INFO", "Task", "开始执行任务: " + task_class);

    if (task_class == "DailyTask") {
        execute_daily_pipeline();
    } else if (const TaskSchema* ts = store_.find_task(task_class)) {
        execute_single_domain_task(*ts, "");
    } else {
        log("WARN", "Task", "未找到任务定义: " + task_class);
    }

    ocr_.unload_if_idle(std::chrono::seconds(15));
    yolo_.unload_if_idle(std::chrono::seconds(15));
    templates_.trim_cache();

    status_.store(RunStatus::Idle, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_task_.clear();
        active_stage_.clear();
        latest_overlay_.active = false;
        latest_overlay_.has_arrow = false;
    }
    log("INFO", "Task", "任务结束: " + task_class);
}

void TaskEngine::execute_daily_pipeline() {
    JsonVal daily_cfg = store_.get_task_config("DailyTask");
    const bool ext_cmd_on = daily_cfg.get("⭐执行外部命令").as_bool(false);
    const std::string ext_cmd = daily_cfg.get("外部命令").as_string();
    const std::string ext_cwd = daily_cfg.get("外部命令起始于").as_string();
    const bool ext_wait = daily_cfg.get("外部命令等待退出").as_bool(false);
    const bool ext_skip_running = daily_cfg.get("外部命令已运行时跳过").as_bool(false);
    const std::string ext_when = daily_cfg.get("外部命令执行时机").is_string()
                                     ? daily_cfg.get("外部命令执行时机").as_string()
                                     : "任务最后";

    if (ext_cmd_on && ext_when == "任务开始" && !ext_cmd.empty()) {
        std::string cmd_err;
        if (!Win32Device::run_external_command(ext_cmd, ext_cwd, ext_wait, ext_skip_running, &cmd_err))
            log("WARN", "EndCmd", cmd_err);
        else
            log("INFO", "EndCmd", "已在一条龙开始前触发外部命令");
    }

    const bool multi_acc = daily_cfg.get("多账户模式").as_bool(false) || daily_cfg.get("启用多账号").as_bool(false);
    std::vector<AccountEntry> accounts = store_.list_accounts();
    if (!multi_acc || accounts.empty()) {
        AccountEntry single;
        single.account_id = "";
        single.username = "当前登录账号";
        accounts = {single};
    }

    std::string summary_rows;
    int executed_stages = 0;
    std::string prev_username;

    for (const auto& acc : accounts) {
        if (stop_flag_.load(std::memory_order_acquire))
            break;
        daily_boat_confirmed_ = false;
        localizer_->invalidate();
        log("INFO", "Daily", "=== 一条龙账号阶段: " + acc.username + " ===");

        // Multi-account LoginMixin masked phone switch
        if (multi_acc && !acc.username.empty() && acc.username != "当前登录账号") {
            if (device_.refresh_game_window().connected()) {
                TaskContext login_ctx(
                    pak_, store_, device_, templates_, ocr_, "LoginFlow",
                    [this](int ms) { return this->wait_or_abort(ms); },
                    [this](std::string_view lv, std::string_view msg) { this->log(lv, "Login", msg); },
                    [this](const FrameBuffer& fb_in, std::string_view banner, const std::vector<OverlayBoxItem>& boxes) {
                        std::lock_guard<std::mutex> lock(this->state_mutex_);
                        this->latest_frame_ = fb_in;
                        this->latest_overlay_.active = true;
                        this->latest_overlay_.status_banner = std::string(banner);
                        this->latest_overlay_.boxes = boxes;
                    },
                    &daily_boat_confirmed_);
                if (!LoginFlow::login_flow(login_ctx, acc.username, prev_username)) {
                    log("WARN", "Login", "账号切换失败，安全跳过该账号日常阶段: " + acc.username);
                    summary_rows += "<tr><td>" + acc.username + "</td><td>登录切号</td><td>失败跳过</td></tr>\n";
                    continue;
                }
            }
            prev_username = acc.username;
        }

        JsonVal eff_daily = store_.get_task_config("DailyTask", acc.account_id);
        for (const auto& stage_cls : store_.daily_fixed_order()) {
            if (stop_flag_.load(std::memory_order_acquire))
                break;
            const TaskSchema* ts = store_.find_task(stage_cls);
            if (!ts)
                continue;
            std::string enable_key = ts->daily_enable_key.empty() ? ts->name : ts->daily_enable_key;
            bool enabled = true;
            if (!ts->daily_group_title.empty()) {
                if (const auto* gp = eff_daily.find(ts->daily_group_title); gp && gp->is_array()) {
                    enabled = false;
                    for (const auto& item : gp->as_array()) {
                        if (item.as_string() == enable_key) { enabled = true; break; }
                    }
                }
            }
            if (const auto* ep = eff_daily.find(enable_key); ep && ep->is_bool())
                enabled = ep->as_bool();
            if (!enabled) {
                log("DEBUG", "Daily", "跳过未勾选阶段: " + enable_key);
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(state_mutex_);
                active_stage_ = acc.username + " · " + enable_key;
            }
            auto t0 = std::chrono::steady_clock::now();
            execute_single_domain_task(*ts, acc.account_id);
            auto sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count();
            executed_stages++;
            summary_rows += "<tr><td>" + acc.username + "</td><td>" + enable_key + "</td><td>完成 (" +
                            std::to_string(sec) + "s)</td></tr>\n";
        }
    }

    std::string html = "<html><body><h2>OK-EF Lite 一条龙执行报告</h2><table border='1' cellpadding='6'>"
                       "<tr><th>账号</th><th>阶段</th><th>状态</th></tr>" +
                       summary_rows + "</table></body></html>";
    write_file_bytes(app_root_ / "logs" / "latest_daily_report.html", html);

    if (daily_cfg.get("邮件发送汇总").as_bool(false) || daily_cfg.get("发送邮件通知").as_bool(false) ||
        daily_cfg.get("邮件通知").as_bool(false)) {
        std::string mail_err;
        JsonVal email_cfg = store_.get_global_config("Email Config");
        if (Win32Device::send_smtp_notification(email_cfg, "日常一条龙完成 (" + std::to_string(executed_stages) + " 项)",
                                                html, &mail_err)) {
            log("INFO", "Notice", "已发送一条龙汇总邮件通知");
        } else {
            log("WARN", "Notice", "邮件发送失败: " + mail_err);
        }
    }

    if (!stop_flag_.load(std::memory_order_acquire)) {
        if (ext_cmd_on && ext_when != "任务开始" && !ext_cmd.empty()) {
            std::string cmd_err;
            if (!Win32Device::run_external_command(ext_cmd, ext_cwd, ext_wait, ext_skip_running, &cmd_err))
                log("WARN", "EndCmd", cmd_err);
            else
                log("INFO", "EndCmd", "已在一条龙完成后触发外部命令");
        }

        if (daily_cfg.get("仅退出游戏").as_bool(false) || daily_cfg.get("Exit After Task").as_bool(false)) {
            log("INFO", "Daily", "一条龙结束，按配置关闭游戏进程");
            device_.close_game(false);
        } else {
            JsonVal basic = store_.get_global_config("Basic Options");
            std::string post_act = basic.get("完成后动作").as_string();
            if (!post_act.empty() && post_act != "保持待机") {
                std::string perr;
                log("INFO", "Daily", "执行完成后系统动作: " + post_act);
                Win32Device::execute_post_action(post_act, device_, &perr);
            }
        }
    }
}

void TaskEngine::execute_combat_step(const JsonVal& battle_cfg) {
    FrameBuffer fb;
    std::string cap_err;
    if (!device_.capture_frame(fb, &cap_err))
        return;

    CombatHudSnapshot hud = analyze_combat_hud(fb.view());
    hud.skill_points = std::max(hud.skill_points, CombatRuntime::compute_sp_bar_progress_4k(fb.view()));
    auto yolo_hits = yolo_.detect(fb.view(), 0.48f, 0.45f);
    bool ended = !yolo_hits.empty();

    CombatDecisionSnapshot dec = combat_.decide_next(hud, battle_cfg, ended);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        latest_frame_ = std::move(fb);
        latest_combat_ = dec;
        latest_overlay_.active = true;
        latest_overlay_.status_banner = "COMBAT · " + dec.chosen_action;
        latest_overlay_.boxes.clear();
        for (const auto& yh : yolo_hits)
            latest_overlay_.boxes.push_back({yh.box, yh.label, 0xFF00FFA2u});
    }

    if (ended)
        return;

    const std::string& act = dec.chosen_action;
    if (act == "e" || act == "1" || act == "2" || act == "3" || act == "4") {
        device_.send_key(act, 45);
    } else if (act.starts_with("ult_") && act.size() == 5) {
        std::string slot(1, act[4]);
        bool hold_mode = battle_cfg.get("终结技释放方式").as_string().find("长按") != std::string::npos;
        device_.send_key(slot, hold_mode ? 520 : 60);
    } else if (act.starts_with("normal_")) {
        double dur = std::clamp(std::atof(act.c_str() + 7), 0.1, 3.0);
        int clicks = std::max(1, static_cast<int>(std::llround(dur / 0.25)));
        for (int i = 0; i < clicks && wait_or_abort(220); ++i)
            device_.click_norm(0.50, 0.50, 0, 30);
    } else if (act.starts_with("sleep_")) {
        int ms = static_cast<int>(std::clamp(std::atof(act.c_str() + 6), 0.05, 15.0) * 1000.0);
        wait_or_abort(ms);
    }
}

void TaskEngine::execute_single_domain_task(const TaskSchema& schema, std::string_view account_id) {
    JsonVal cfg = store_.get_task_config(schema.class_name, account_id);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        active_stage_ = schema.name;
    }

    auto make_task_ctx = [&]() {
        TaskContext tc(
            pak_, store_, device_, templates_, ocr_, schema.name,
            [this](int ms) { return this->wait_or_abort(ms); },
            [this, cls = schema.class_name](std::string_view lv, std::string_view msg) { this->log(lv, cls, msg); },
            [this](const FrameBuffer& fb_in, std::string_view banner, const std::vector<OverlayBoxItem>& boxes) {
                std::lock_guard<std::mutex> lock(this->state_mutex_);
                this->latest_frame_ = fb_in;
                this->latest_overlay_.active = true;
                this->latest_overlay_.status_banner = std::string(banner);
                this->latest_overlay_.boxes = boxes;
            },
            &daily_boat_confirmed_);
        tc.set_arrow_overlay_callback(
            [this](bool has_arrow, double angle_deg, std::string_view banner, const std::vector<OverlayBoxItem>& boxes) {
                std::lock_guard<std::mutex> lock(this->state_mutex_);
                this->latest_overlay_.active = true;
                this->latest_overlay_.has_arrow = has_arrow;
                this->latest_overlay_.arrow_angle_deg = angle_deg;
                this->latest_overlay_.status_banner = std::string(banner);
                if (!boxes.empty())
                    this->latest_overlay_.boxes = boxes;
            });
        return tc;
    };

    if (schema.class_name == "TestStartGame") {
        TaskContext ctx = make_task_ctx();
        bool handled = false;
        Batch1Tasks::try_dispatch(schema.class_name, ctx, cfg, handled);
        return;
    }

    GameWindowInfo gw = device_.refresh_game_window();
    if (!gw.connected()) {
        log("WARN", schema.class_name, "未检测到 Endfield.exe 游戏窗口 (需 16:9 >= 1280x720)，已预检配置并安全跳过设备交互");
        if (schema.class_name.find("Navigate") != std::string::npos ||
            schema.class_name.find("Delivery") != std::string::npos) {
            JsonVal nav_cfg = store_.get_global_config("Nav Config");
            auto plan = nav_.plan_path("map01_4", 0.0, 0.0, 48.0, 48.0, nav_cfg);
            log("INFO", schema.class_name, "离线网格规划校验 (" + plan.map_id + "): " + plan.message);
        }
        wait_or_abort(120);
        return;
    }

    // 1. Batch-1 Pure-UI, Dijiang & World Triggers (16 schemas)
    {
        TaskContext ctx = make_task_ctx();
        bool handled = false;
        bool ok = Batch1Tasks::try_dispatch(schema.class_name, ctx, cfg, handled);
        if (handled) {
            log(ok ? "INFO" : "WARN", schema.class_name,
                ok ? (schema.name + " 状态机执行完成") : (schema.name + " 状态机未满足条件或提前结束"));
            return;
        }
    }

    // 2. Liaison, Dungeon, Boss, Arena, TimedCombat & TemplateMonitor Suite (11 schemas)
    {
        TaskContext ctx = make_task_ctx();
        bool handled = false;
        bool ok = CombatSuite::try_dispatch(schema.class_name, ctx, yolo_, combat_, cfg, handled);
        if (handled) {
            log(ok ? "INFO" : "WARN", schema.class_name,
                ok ? (schema.name + " 状态机执行完成") : (schema.name + " 状态机未满足条件或提前结束"));
            return;
        }
    }

    // 3. Regional Economy, Delegation, Farm, 28-Route Photo, 3D Delivery & ItemNavigator Suite (9 schemas)
    {
        TaskContext ctx = make_task_ctx();
        bool handled = false;
        bool ok = WorldNavTasks::try_dispatch(schema.class_name, ctx, nav_, *localizer_, *item_nav_,
                                              cfg, account_id, handled);
        if (handled) {
            log(ok ? "INFO" : "WARN", schema.class_name,
                ok ? (schema.name + " 状态机执行完成") : (schema.name + " 状态机未满足条件或提前结束"));
            return;
        }
    }
    log("WARN", schema.class_name, "未识别的任务类型: " + schema.class_name);
}

bool TaskEngine::is_trigger_enabled(std::string_view class_name) const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    auto it = trigger_enabled_.find(std::string(class_name));
    return it != trigger_enabled_.end() && it->second;
}

void TaskEngine::set_trigger_enabled(std::string_view class_name, bool enabled) {
    bool need_spawn = false;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        trigger_enabled_[std::string(class_name)] = enabled;
        need_spawn = enabled && !trigger_thread_.joinable();
    }
    if (need_spawn) {
        quit_triggers_.store(false, std::memory_order_release);
        trigger_thread_ = std::thread(&TaskEngine::trigger_loop, this);
    }
    log("INFO", "Trigger", std::string(class_name) + (enabled ? " 实时触发器已开启" : " 实时触发器已关闭"));
}

void TaskEngine::trigger_loop() {
    while (!quit_triggers_.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(220));
        if (quit_triggers_.load(std::memory_order_acquire))
            break;
        if (status_.load(std::memory_order_acquire) != RunStatus::Idle)
            continue;

        bool any_on = false;
        bool auto_combat = false, auto_pick = false, auto_dialog = false, item_nav_on = false;
        {
            std::lock_guard<std::mutex> lock(state_mutex_);
            for (const auto& [k, v] : trigger_enabled_) {
                if (!v) continue;
                any_on = true;
                if (k == "AutoCombatTask") auto_combat = true;
                if (k == "AutoPickTask") auto_pick = true;
                if (k == "AutoInteractionTask" || k == "AutoSkipDialogTask") auto_dialog = true;
                if (k == "ItemNavigatorTask") item_nav_on = true;
            }
        }
        if (!any_on)
            continue;

        GameWindowInfo gw = device_.refresh_game_window();
        if (!gw.connected())
            continue;

        TaskContext trig_ctx(
            pak_, store_, device_, templates_, ocr_, "WorldTrigger",
            [this](int ms) {
                int elapsed = 0;
                while (elapsed < ms) {
                    if (this->quit_triggers_.load(std::memory_order_acquire) ||
                        this->status_.load(std::memory_order_acquire) != RunStatus::Idle)
                        return false;
                    int step = std::min(50, ms - elapsed);
                    std::this_thread::sleep_for(std::chrono::milliseconds(step));
                    elapsed += step;
                }
                return !this->quit_triggers_.load(std::memory_order_acquire) &&
                       this->status_.load(std::memory_order_acquire) == RunStatus::Idle;
            },
            [this](std::string_view lv, std::string_view msg) { this->log(lv, "Trigger", msg); },
            [this](const FrameBuffer& fb_in, std::string_view banner, const std::vector<OverlayBoxItem>& boxes) {
                std::lock_guard<std::mutex> lock(this->state_mutex_);
                this->latest_frame_ = fb_in;
                this->latest_overlay_.active = true;
                this->latest_overlay_.status_banner = std::string(banner);
                this->latest_overlay_.boxes = boxes;
            });
        trig_ctx.set_arrow_overlay_callback(
            [this](bool has_arrow, double angle_deg, std::string_view banner, const std::vector<OverlayBoxItem>& boxes) {
                std::lock_guard<std::mutex> lock(this->state_mutex_);
                this->latest_overlay_.active = true;
                this->latest_overlay_.has_arrow = has_arrow;
                this->latest_overlay_.arrow_angle_deg = angle_deg;
                this->latest_overlay_.status_banner = std::string(banner);
                if (!boxes.empty())
                    this->latest_overlay_.boxes = boxes;
            });

        if (auto_combat)
            CombatRuntime::run_trigger_auto_combat_step(trig_ctx, yolo_, combat_, store_.get_global_config("Battle Config"));
        if (auto_dialog)
            Batch1Tasks::run_trigger_auto_interaction(trig_ctx, store_.get_task_config("AutoInteractionTask"));
        if (auto_pick)
            Batch1Tasks::run_trigger_auto_pick(trig_ctx, store_.get_task_config("AutoPickTask"));
        if (item_nav_on)
            item_nav_->tick(trig_ctx, *localizer_, store_.get_task_config("ItemNavigatorTask"));
    }
}

std::vector<ScriptEntry> TaskEngine::list_scripts() const {
    std::vector<ScriptEntry> out;
    std::error_code ec;
    for (const auto& de : std::filesystem::directory_iterator(app_root_ / "scripts", ec)) {
        if (!de.is_regular_file() || de.path().extension() != L".json")
            continue;
        std::string raw;
        if (!read_file_bytes(de.path(), raw))
            continue;
        JsonVal j = JsonVal::parse_or_null(raw);
        ScriptEntry se;
        se.name = j.get("name").is_string() ? j.get("name").as_string() : wide_to_utf8(de.path().stem().wstring());
        se.path = de.path();
        se.description = j.get("description").as_string();
        se.step_count = static_cast<int>(j.get("steps").size());
        out.push_back(std::move(se));
    }
    return out;
}

bool TaskEngine::create_sample_script(std::string_view name, std::string* err) {
    JsonVal root = JsonVal::object();
    root.set("name", JsonVal(std::string(name)));
    root.set("description", JsonVal("战术自定义脚本（支持 key / click / sleep / wait_tpl / nav_to）"));
    JsonVal steps = JsonVal::array();
    JsonVal s1 = JsonVal::object(); s1.set("op", JsonVal("key")); s1.set("key", JsonVal("m")); steps.push_back(s1);
    JsonVal s2 = JsonVal::object(); s2.set("op", JsonVal("sleep")); s2.set("ms", JsonVal(500)); steps.push_back(s2);
    JsonVal s3 = JsonVal::object(); s3.set("op", JsonVal("key")); s3.set("key", JsonVal("esc")); steps.push_back(s3);
    root.set("steps", std::move(steps));

    auto out_p = app_root_ / "scripts" / (std::string(name) + ".json");
    if (!write_file_bytes(out_p, root.dump(2))) {
        if (err) *err = "无法创建脚本文件";
        return false;
    }
    return true;
}

bool TaskEngine::run_script(const std::filesystem::path& path) {
    std::string raw;
    if (!read_file_bytes(path, raw))
        return false;
    JsonVal j = JsonVal::parse_or_null(raw);
    const auto& steps = j.get("steps").as_array();
    log("INFO", "Script", "执行脚本: " + wide_to_utf8(path.filename().wstring()) + " (" + std::to_string(steps.size()) + " 步)");
    for (const auto& st : steps) {
        std::string op = st.get("op").as_string();
        if (op == "key")
            device_.send_key(st.get("key").as_string(), static_cast<int>(st.get("hold_ms").as_int(40)));
        else if (op == "click")
            device_.click_norm(st.get("nx").as_number(0.5), st.get("ny").as_number(0.5));
        else if (op == "sleep")
            std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp<int>(static_cast<int>(st.get("ms").as_int(200)), 1, 10000)));
    }
    return true;
}

std::vector<PluginEntry> TaskEngine::list_plugins() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return plugins_;
}

bool TaskEngine::import_plugin_manifest(const std::filesystem::path& path, std::string* err) {
    std::string raw;
    if (!read_file_bytes(path, raw)) {
        if (err) *err = "无法读取插件清单";
        return false;
    }
    JsonVal j = JsonVal::parse_or_null(raw);
    if (!j.is_object() || !j.get("id").is_string()) {
        if (err) *err = "插件清单必须包含 id 字段";
        return false;
    }

    auto dst = app_root_ / "plugins" / path.filename();
    std::error_code ec;
    if (std::filesystem::weakly_canonical(path, ec) != std::filesystem::weakly_canonical(dst, ec)) {
        std::filesystem::copy_file(path, dst, std::filesystem::copy_options::overwrite_existing, ec);
    }

    PluginEntry pe;
    pe.id = j.get("id").as_string();
    pe.name = j.get("name").is_string() ? j.get("name").as_string() : pe.id;
    pe.version = j.get("version").is_string() ? j.get("version").as_string() : "1.0.0";
    pe.author = j.get("author").as_string();
    pe.description = j.get("description").as_string();
    pe.enabled = j.get("enabled").as_bool(true);
    pe.path = dst;

    std::lock_guard<std::mutex> lock(state_mutex_);
    for (auto& ex : plugins_) {
        if (ex.id == pe.id) {
            ex = std::move(pe);
            return true;
        }
    }
    plugins_.push_back(std::move(pe));
    return true;
}

void TaskEngine::set_plugin_enabled(std::string_view id, bool enabled) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    for (auto& p : plugins_) {
        if (p.id == id)
            p.enabled = enabled;
    }
}

} // namespace okef
