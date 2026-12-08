#include "combat_suite.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <unordered_map>

namespace okef {

namespace {

std::string digits_only(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c >= '0' && c <= '9')
            out.push_back(c);
    }
    return out;
}

bool parse_ymd_days(std::string_view ymd, long long& out_days) noexcept {
    if (ymd.size() < 10)
        return false;
    int y = std::atoi(std::string(ymd.substr(0, 4)).c_str());
    int m = std::atoi(std::string(ymd.substr(5, 2)).c_str());
    int d = std::atoi(std::string(ymd.substr(8, 2)).c_str());
    if (y < 1970 || m < 1 || m > 12 || d < 1 || d > 31)
        return false;
    // Howard Hinnant civil-from-days inverse
    y -= (m <= 2) ? 1 : 0;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * static_cast<unsigned>(m + (m > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    out_days = static_cast<long long>(era) * 146097LL + static_cast<long long>(doe) - 719468LL;
    return true;
}

std::string today_ymd_string() {
    std::time_t now = std::time(nullptr);
    std::tm tm_now{};
    localtime_s(&tm_now, &now);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm_now.tm_year + 1900, tm_now.tm_mon + 1, tm_now.tm_mday);
    return buf;
}

std::unordered_map<std::string, std::string> load_char_en_to_zh(const PakArchive& pak) {
    std::unordered_map<std::string, std::string> out;
    if (PakView pv = pak.find("data/characters.json"); pv.valid()) {
        JsonVal j = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/characters.json");
        if (j.is_object()) {
            for (const auto& [k, v] : j.as_object()) {
                std::string en = v.get("en").is_string() ? v.get("en").as_string() : k;
                std::string zh = v.get("zh").as_string();
                if (!en.empty() && !zh.empty())
                    out[en] = zh;
            }
        }
    }
    out["endministrator_female"] = "管理员";
    out["endministrator_male"] = "管理员";
    return out;
}

std::string lookup_char_zh_to_en(const PakArchive& pak, std::string_view target_zh) {
    if (PakView pv = pak.find("data/characters.json"); pv.valid()) {
        JsonVal j = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/characters.json");
        if (j.is_object()) {
            for (const auto& [k, v] : j.as_object()) {
                if (v.get("zh").as_string() == target_zh)
                    return v.get("en").is_string() ? v.get("en").as_string() : k;
            }
        }
    }
    return "zhuang_fangyi";
}

bool start_touch_challenge(TaskContext& ctx) {
    ctx.set_stage_banner("靠近协议空间起点并触碰挑战");
    for (int step = 0; step < 14; ++step) {
        if (!ctx.sleep_ms(0))
            return false;
        if (ctx.in_combat_world(true))
            return true;
        static constexpr std::string_view kTouchWords[] = {"触碰", "开启", "启动", "挑战", "开始"};
        if (ctx.find_feature("pick_f", std::nullopt, 0.75, false).found ||
            ctx.find_ocr_any(kTouchWords, ScreenPos::kCenter, false).has_value()) {
            ctx.press_key("f", 500);
            return true;
        }
        if (!ctx.hold_key_ms("w", 450, true))
            return false;
    }
    ctx.press_key("f", 400);
    return true;
}

bool wait_battle_space_ready(TaskContext& ctx, double timeout_s = 60.0,
                             std::optional<NormBox> mechanics_close_roi = std::nullopt) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(3.0, timeout_s) * 1000.0));
    while (std::chrono::steady_clock::now() < deadline) {
        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;
        if (mechanics_close_roi.has_value()) {
            if (auto ch = ctx.find_feature_in_frame(fb, "close", *mechanics_close_roi, 0.75, false); ch.found) {
                ctx.click_box(ch.box, 450);
                continue;
            }
        }
        if (ctx.find_feature_in_frame(fb, "battle_space_left", std::nullopt, 0.76, true).found)
            return true;
        if (!ctx.sleep_ms(300))
            return false;
    }
    return false;
}

bool approach_and_claim_protocol_reward(TaskContext& ctx, YoloDetector& yolo, bool use_stamina) {
    if (!use_stamina)
        return true;
    ctx.set_stage_banner("寻路靠近结算奖励柱");
    bool opened_claim = false;
    for (int attempt = 0; attempt < 22; ++attempt) {
        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;
        if (ctx.find_feature_in_frame(fb, "get_claim_page", std::nullopt, 0.76, true).found ||
            ctx.find_feature_in_frame(fb, "battle_cost_x1", std::nullopt, 0.76, true).found) {
            opened_claim = true;
            break;
        }
        if (ctx.find_feature_in_frame(fb, "pick_f", std::nullopt, 0.75, true).found) {
            ctx.press_key("f", 600);
            continue;
        }

        auto dets = yolo.detect(fb.view(), 0.38f, 0.45f);
        if (!dets.empty()) {
            const auto& best = dets.front();
            ctx.align_x_to_center(best.box.cx(), 0.035, 420.0);
            ctx.hold_key_ms("w", 550, true);
            ctx.press_key("f", 300);
            ctx.alt_click_box(best.box, 350);
        } else if (attempt % 4 == 3) {
            // _escape_blocked_view: middle-click reset camera + strafe right
            ctx.middle_click_norm(0.5, 0.5, 180);
            ctx.hold_key_ms("d", 1200, false);
        } else {
            ctx.device().rotate_camera_yaw(45.0);
            ctx.sleep_ms(200);
        }
    }

    if (!opened_claim)
        opened_claim = ctx.wait_feature("get_claim_page", std::nullopt, 3.0, 0.76).found;
    if (!opened_claim)
        return false;

    ctx.wait_click_feature("battle_cost_x1", std::nullopt, 4.0, 0.75, 400);
    if (!ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.627, 0.802, 0.670, 0.965), 4.0, 0.75, 600))
        ctx.click_confirm(3.0);
    ctx.wait_pop_up(5.0);
    return true;
}

} // namespace

// ============================================================================
// 1. LoginFlow (LoginMixin 1:1 port)
// ============================================================================

std::optional<RectI> LoginFlow::match_masked_phone_row(std::string_view phone,
                                                       std::string_view prev_phone,
                                                       const std::vector<OcrBoxLine>& ocr_lines,
                                                       int frame_h) {
    std::string clean_phone = digits_only(phone);
    std::string prefix, suffix;
    if (clean_phone.size() >= 7) {
        prefix = clean_phone.substr(0, 3);
        suffix = clean_phone.substr(clean_phone.size() - 4);
    } else {
        std::string trimmed(phone);
        if (trimmed.empty())
            return std::nullopt;
        prefix = trimmed;
    }

    struct RowCand {
        RectI rect;
        bool has_recent{false};
    };
    std::vector<RowCand> cands;

    // Case A: Single OCR box already contains masked phone (e.g., "138****8000")
    for (const auto& ln : ocr_lines) {
        if (suffix.empty()) {
            if (ln.text.find(prefix) != std::string::npos)
                cands.push_back({ln.box, false});
            continue;
        }
        auto p1 = ln.text.find(prefix);
        auto p2 = ln.text.rfind(suffix);
        if (p1 != std::string::npos && p2 != std::string::npos && p2 >= p1 + prefix.size())
            cands.push_back({ln.box, false});
    }

    // Case B: Split prefix_box and suffix_box on same row (asterisks dropped by OCR det)
    if (!suffix.empty()) {
        for (std::size_t i = 0; i < ocr_lines.size(); ++i) {
            if (ocr_lines[i].text.find(prefix) == std::string::npos)
                continue;
            const RectI& b1 = ocr_lines[i].box;
            for (std::size_t j = 0; j < ocr_lines.size(); ++j) {
                if (i == j || ocr_lines[j].text.find(suffix) == std::string::npos)
                    continue;
                const RectI& b2 = ocr_lines[j].box;
                if (b2.cx() <= b1.cx())
                    continue;
                double max_h = static_cast<double>(std::max(b1.h, b2.h));
                if (std::abs(b1.cy() - b2.cy()) > max_h * 0.80)
                    continue;
                double gap = static_cast<double>(b2.x - b1.right());
                double max_w = static_cast<double>(std::max(b1.w, b2.w));
                if (gap > max_w * 6.0)
                    continue;

                int rx0 = std::min(b1.x, b2.x);
                int ry0 = std::min(b1.y, b2.y);
                int rx1 = std::max(b1.right(), b2.right());
                int ry1 = std::max(b1.bottom(), b2.bottom());
                RectI merged{rx0, ry0, rx1 - rx0, ry1 - ry0};
                bool dup = false;
                for (const auto& ex : cands) {
                    if (std::abs(ex.rect.cy() - merged.cy()) <= std::max(8, merged.h / 2)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup)
                    cands.push_back({merged, false});
            }
        }
    }

    if (cands.empty())
        return std::nullopt;

    // Attach "最近" badge below or adjacent to candidate row
    const int band_pad = std::max(24, static_cast<int>(frame_h * 0.048));
    for (auto& c : cands) {
        for (const auto& ln : ocr_lines) {
            if (ln.text.find("最近") == std::string::npos)
                continue;
            int dy = ln.box.cy() - c.rect.cy();
            if (dy >= -c.rect.h / 2 && dy <= c.rect.h + band_pad) {
                c.has_recent = true;
                break;
            }
        }
    }

    if (cands.size() > 1 && !prev_phone.empty()) {
        const bool want_recent = (digits_only(prev_phone) == clean_phone && !clean_phone.empty()) || (prev_phone == phone);
        std::sort(cands.begin(), cands.end(), [&](const RowCand& a, const RowCand& b) {
            if (a.has_recent != b.has_recent)
                return a.has_recent == want_recent;
            return a.rect.y < b.rect.y;
        });
    } else {
        std::sort(cands.begin(), cands.end(), [](const RowCand& a, const RowCand& b) {
            return a.rect.y < b.rect.y;
        });
    }
    return cands.front().rect;
}

bool LoginFlow::login_flow(TaskContext& ctx, std::string_view username, std::string_view previous_username) {
    if (username.empty() || username == "当前登录账号")
        return ctx.ensure_main(true, 90.0);

    ctx.set_stage_banner("多账号切换 · 检查当前会话");
    const bool already_in_game = ctx.in_world(true) ||
                                 ctx.find_ocr("ms", box_ltrb(0.0, 0.90, 0.22, 1.0), false).has_value();
    if (already_in_game) {
        if (!ctx.ensure_main(true, 60.0))
            return false;
        ctx.press_key("esc", 600);
        if (ctx.wait_click_feature("main_out", std::nullopt, 5.0, 0.60, 500))
            ctx.click_confirm(5.0);
    }

    ctx.set_stage_banner("多账号切换 · 等待登录主页");
    MatchHit logout_btn = ctx.wait_feature("logout", std::nullopt, 120.0, 0.72);
    if (!logout_btn.found) {
        ctx.log_warn("login_flow: 等待登录页 logout 图标超时");
        return false;
    }
    ctx.click_box(logout_btn.box, 600);
    ctx.device().bring_to_front();
    ctx.wait_click_feature("log_out_confirm", std::nullopt, 5.0, 0.72, 800);

    ctx.set_stage_banner("多账号切换 · 展开最近登录账号下拉框");
    auto recent_hit = ctx.wait_click_ocr("最近", ScreenPos::kCenter, 10.0, 650);
    double recent_bottom_norm = 0.35;
    if (recent_hit.has_value() && ctx.frame_height() > 0)
        recent_bottom_norm = std::clamp(static_cast<double>(recent_hit->box.bottom()) / ctx.frame_height(), 0.15, 0.85);

    auto lines = ctx.ocr_region(box_ltrb(0.0, recent_bottom_norm, 1.0, 1.0), true, 0.38);
    auto target_row = match_masked_phone_row(username, previous_username, lines, ctx.frame_height());
    if (!target_row.has_value()) {
        ctx.log_warn("login_flow: 未在下拉列表中匹配到掩码手机号");
        return false;
    }

    ctx.device().bring_to_front();
    ctx.click_box(*target_row, 550);
    ctx.wait_click_ocr("登录", ScreenPos::kCenter, 6.0, 1000);

    // Wait for logout entry screen and tap center to enter game world
    if (ctx.wait_feature("logout", std::nullopt, 30.0, 0.72).found)
        ctx.click_norm(0.50, 0.50, 1200);

    return ctx.ensure_main(true, 120.0);
}

bool LoginFlow::relogin_same_account(TaskContext& ctx) {
    ctx.set_stage_banner("重建连接 · 同账号退出重登");
    if (!ctx.ensure_main(true, 60.0))
        return false;
    ctx.press_key("esc", 600);
    if (!ctx.wait_click_feature("main_out", std::nullopt, 5.0, 0.60, 500))
        return false;
    ctx.click_confirm(5.0);
    if (!ctx.wait_feature("logout", std::nullopt, 120.0, 0.72).found)
        return false;
    ctx.click_norm(0.50, 0.50, 1200);
    return ctx.ensure_main(true, 120.0);
}

// ============================================================================
// 2. CombatRuntime (BattleMixin HUD + TimedCombatLogic + AutoCombatLogic)
// ============================================================================

std::array<std::string, 4> CombatRuntime::detect_team_portraits(TaskContext& ctx, const FrameBuffer& fb) {
    std::array<std::string, 4> team = {"?", "?", "?", "?"};
    if (fb.empty())
        return team;

    const auto en_to_zh = load_char_en_to_zh(ctx.pak());
    const RectI hud_roi = box_ltrb(0.0, 0.68, 0.52, 1.0).to_pixels(fb.width, fb.height);

    struct RawHit {
        int cx{0};
        double score{0.0};
        std::string zh;
    };
    std::vector<RawHit> hits;

    for (const auto& tpl_name : ctx.templates().names()) {
        if (!tpl_name.starts_with("battle_icon_") || tpl_name.find("__v") != std::string::npos)
            continue;
        std::string en_key = tpl_name.substr(12);
        auto it = en_to_zh.find(en_key);
        if (it == en_to_zh.end())
            continue;
        MatchHit mh = ctx.templates().find_in_roi(fb.view(), tpl_name, hud_roi, 0.76);
        if (mh.found)
            hits.push_back({mh.box.cx(), mh.score, it->second});
    }

    if (hits.empty())
        return team;

    std::sort(hits.begin(), hits.end(), [](const RawHit& a, const RawHit& b) { return a.cx < b.cx; });

    const int cluster_dist = std::max(18, static_cast<int>(fb.width * 0.032));
    std::vector<RawHit> clusters;
    for (const auto& h : hits) {
        if (!clusters.empty() && std::abs(h.cx - clusters.back().cx) <= cluster_dist) {
            if (h.score > clusters.back().score)
                clusters.back() = h;
        } else {
            clusters.push_back(h);
        }
    }

    for (std::size_t i = 0; i < std::min<std::size_t>(4, clusters.size()); ++i)
        team[i] = clusters[i].zh;
    return team;
}

std::optional<int> CombatRuntime::detect_current_char_index(TaskContext& ctx, const FrameBuffer& fb) {
    if (fb.empty())
        return std::nullopt;
    MatchHit arrow = ctx.find_feature_in_frame(fb, "main_char", box_ltrb(0.0, 0.68, 0.50, 1.0), 0.74, false);
    if (!arrow.found)
        return std::nullopt;
    double nx = static_cast<double>(arrow.box.cx()) / static_cast<double>(fb.width);
    // Squad slots 1..4 span normalized X ~ [0.04 .. 0.36]
    int slot = std::clamp(static_cast<int>((nx - 0.03) / 0.082), 0, 3);
    return slot;
}

double CombatRuntime::compute_sp_bar_progress_4k(const ImageView& fb) noexcept {
    if (!fb.valid())
        return 0.0;
    // 3-segment SP bar scaled from 4K HUD reference:
    // Segment 1: [0.4120, 0.4650], Segment 2: [0.4730, 0.5260], Segment 3: [0.5340, 0.5870] at Y [0.876, 0.885]
    static constexpr double kSegX[3][2] = {
        {0.4120, 0.4650},
        {0.4730, 0.5260},
        {0.5340, 0.5870},
    };
    const int y0 = std::clamp(static_cast<int>(std::llround(fb.height * 0.876)), 0, fb.height - 1);
    const int y1 = std::clamp(static_cast<int>(std::llround(fb.height * 0.885)), y0 + 1, fb.height);

    double total_sp = 0.0;
    for (int seg = 0; seg < 3; ++seg) {
        int x0 = std::clamp(static_cast<int>(std::llround(fb.width * kSegX[seg][0])), 0, fb.width - 1);
        int x1 = std::clamp(static_cast<int>(std::llround(fb.width * kSegX[seg][1])), x0 + 1, fb.width);
        int lit_cols = 0;
        int total_cols = std::max(1, x1 - x0);
        for (int x = x0; x < x1; ++x) {
            int bright = 0;
            for (int y = y0; y < y1; ++y) {
                std::uint32_t px = fb.pixels[static_cast<std::size_t>(y) * fb.stride + x];
                std::uint8_t b = static_cast<std::uint8_t>(px & 0xFFu);
                std::uint8_t g = static_cast<std::uint8_t>((px >> 8) & 0xFFu);
                std::uint8_t r = static_cast<std::uint8_t>((px >> 16) & 0xFFu);
                // Bright yellow/gold or white-hot filled SP bar pixel
                if ((r >= 205 && g >= 170 && b <= 145) || (r >= 235 && g >= 235 && b >= 220))
                    ++bright;
            }
            if (bright * 2 >= (y1 - y0))
                ++lit_cols;
        }
        double seg_frac = static_cast<double>(lit_cols) / static_cast<double>(total_cols);
        total_sp += seg_frac;
    }
    return std::clamp(std::round(total_sp * 100.0) / 100.0, 0.0, 3.0);
}

std::vector<std::string> CombatRuntime::generate_damage_rotation(const PakArchive& pak,
                                                                 const std::array<std::string, 4>& team_zh) {
    struct BaselineEntry {
        double value{0.0};
        double conservative{0.0};
        double link4{0.0};
        std::string req_attach;
    };
    std::unordered_map<std::string, BaselineEntry> db;
    if (PakView pv = pak.find("data/damage_baseline.json"); pv.valid()) {
        JsonVal arr = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/damage_baseline.json");
        if (arr.is_array()) {
            for (const auto& row : arr.as_array()) {
                std::string nm = row.get("character").as_string();
                if (nm.empty())
                    continue;
                BaselineEntry be;
                be.value = row.get("cycle_expect").as_number(0.0);
                if (be.value <= 0.0 && row.get("skills").is_array()) {
                    for (const auto& sk : row.get("skills").as_array()) {
                        if (sk.get("type").as_string() == "战技") {
                            be.value = std::max(be.value, sk.get("full_expect").as_number(
                                                              sk.get("crit_expect").as_number(0.0)));
                        }
                    }
                }
                be.conservative = row.get("cycle_expect_conservative").as_number(be.value);
                be.link4 = row.get("cycle_expect_link4").as_number(be.value);
                be.req_attach = row.get("full_caliber_requires").get("attach").as_string();
                db[nm] = std::move(be);
            }
        }
    }

    std::unordered_map<std::string, std::string> elem_by_zh;
    if (PakView pv = pak.find("data/character_skills_summary.json"); pv.valid()) {
        JsonVal sj = JsonVal::parse_or_null(pv.as_string());
        pak.evict_cached("data/character_skills_summary.json");
        if (sj.is_object()) {
            for (const auto& [_, obj] : sj.as_object()) {
                std::string nm = obj.get("name").as_string();
                std::string el = obj.get("element").as_string();
                if (!nm.empty() && !el.empty())
                    elem_by_zh[nm] = el;
            }
        }
    }

    bool has_combo_applier = false;
    for (const auto& m : team_zh) {
        if (m == "黎风")
            has_combo_applier = true;
    }

    struct SlotNode {
        int slot{0};
        double val{0.0};
        std::string req_elem;
        std::string own_elem;
    };
    std::vector<SlotNode> nodes;
    for (int i = 0; i < 4; ++i) {
        const std::string& nm = team_zh[static_cast<std::size_t>(i)];
        SlotNode nd;
        nd.slot = i;
        nd.own_elem = elem_by_zh[nm];
        if (nm != "?" && !nm.empty()) {
            if (auto it = db.find(nm); it != db.end()) {
                bool attach_ok = true;
                if (!it->second.req_attach.empty()) {
                    attach_ok = false;
                    for (int j = 0; j < 4; ++j) {
                        if (j != i && elem_by_zh[team_zh[static_cast<std::size_t>(j)]] == it->second.req_attach) {
                            attach_ok = true;
                            break;
                        }
                    }
                }
                if (!attach_ok) {
                    nd.val = it->second.conservative;
                } else {
                    nd.val = has_combo_applier ? it->second.link4 : it->second.value;
                    nd.req_elem = it->second.req_attach;
                }
            }
        }
        nodes.push_back(std::move(nd));
    }

    std::sort(nodes.begin(), nodes.end(), [](const SlotNode& a, const SlotNode& b) {
        if (std::abs(a.val - b.val) > 1e-6)
            return a.val > b.val;
        return a.slot < b.slot;
    });

    std::vector<SlotNode> placed;
    while (!nodes.empty()) {
        bool picked = false;
        for (auto it = nodes.begin(); it != nodes.end(); ++it) {
            bool fed = it->req_elem.empty() || (it->own_elem == it->req_elem);
            if (!fed) {
                for (const auto& p : placed) {
                    if (p.own_elem == it->req_elem) {
                        fed = true;
                        break;
                    }
                }
            }
            if (fed) {
                placed.push_back(*it);
                nodes.erase(it);
                picked = true;
                break;
            }
        }
        if (!picked) {
            placed.insert(placed.end(), nodes.begin(), nodes.end());
            break;
        }
    }

    std::vector<std::string> out;
    out.reserve(4);
    for (const auto& p : placed)
        out.push_back(std::to_string(p.slot + 1));
    return out;
}

std::vector<std::string> CombatRuntime::generate_auto_rotation(const PakArchive& pak,
                                                               const std::array<std::string, 4>& team_zh,
                                                               bool include_ult,
                                                               std::optional<int> active_slot_0based) {
    auto dmg_order = generate_damage_rotation(pak, team_zh);
    std::vector<std::string> seq;
    for (std::size_t seg = 0; seg < dmg_order.size(); ++seg) {
        const std::string& tok = dmg_order[seg];
        seq.push_back(tok);
        if (include_ult)
            seq.push_back("ult_" + tok);
        if (seg == 0 || seg == 2)
            seq.push_back("e");
        seq.push_back("normal_12.5");
    }

    if (active_slot_0based.has_value() && *active_slot_0based >= 0 && *active_slot_0based < 4) {
        std::string target_tok = std::to_string(*active_slot_0based + 1);
        auto it = std::find(seq.begin(), seq.end(), target_tok);
        if (it != seq.end() && it != seq.begin())
            std::rotate(seq.begin(), it, seq.end());
    }
    return seq;
}

int CombatRuntime::count_arena_cards(const ImageView& fb) noexcept {
    if (!fb.valid())
        return 0;
    int count = 0;
    for (int index = 0; index < 5; ++index) {
        const double left = 0.14 + index * 0.144;
        const RectI patch = box_ltrb(left, 0.25, left + 0.025, 0.29).to_pixels(fb.width, fb.height);
        const double digit_left = 0.089 + index * 0.144;
        const RectI digit = box_ltrb(digit_left, 0.238, digit_left + 0.022, 0.276).to_pixels(fb.width, fb.height);
        if (patch.empty() || digit.empty())
            break;

        int white_ok = 0, patch_tot = patch.w * patch.h;
        for (int y = patch.y; y < patch.bottom(); ++y) {
            const auto* row = fb.pixels + static_cast<std::size_t>(y) * fb.stride;
            for (int x = patch.x; x < patch.right(); ++x) {
                std::uint32_t px = row[x];
                int b = px & 0xFF, g = (px >> 8) & 0xFF, r = (px >> 16) & 0xFF;
                int mn = std::min({r, g, b}), mx = std::max({r, g, b});
                if (mn > 180 && (mx - mn) < 25)
                    ++white_ok;
            }
        }

        int dark_ok = 0, digit_tot = digit.w * digit.h;
        for (int y = digit.y; y < digit.bottom(); ++y) {
            const auto* row = fb.pixels + static_cast<std::size_t>(y) * fb.stride;
            for (int x = digit.x; x < digit.right(); ++x) {
                std::uint32_t px = row[x];
                int b = px & 0xFF, g = (px >> 8) & 0xFF, r = (px >> 16) & 0xFF;
                if (std::max({r, g, b}) < 110)
                    ++dark_ok;
            }
        }

        if (static_cast<double>(white_ok) / patch_tot < 0.70 ||
            static_cast<double>(dark_ok) / digit_tot < 0.12) {
            break;
        }
        ++count;
    }
    return count;
}

bool CombatRuntime::is_arena_over_ten(const ImageView& fb) noexcept {
    if (!fb.valid())
        return false;
    RectI patch = box_ltrb(0.68, 0.80, 0.82, 0.825).to_pixels(fb.width, fb.height);
    if (patch.empty())
        return false;
    int red_cnt = 0, tot = patch.w * patch.h;
    for (int y = patch.y; y < patch.bottom(); ++y) {
        const auto* row = fb.pixels + static_cast<std::size_t>(y) * fb.stride;
        for (int x = patch.x; x < patch.right(); ++x) {
            std::uint32_t px = row[x];
            int b = px & 0xFF, g = (px >> 8) & 0xFF, r = (px >> 16) & 0xFF;
            if (r > 200 && g < 120 && b < 130)
                ++red_cnt;
        }
    }
    return static_cast<double>(red_cnt) / tot > 0.20;
}

int CombatRuntime::select_dated_sequence_index(std::string_view start_ymd, std::string_view today_ymd,
                                               int seq_len) noexcept {
    if (seq_len <= 0)
        return 0;
    long long d0 = 0, d1 = 0;
    if (!parse_ymd_days(start_ymd, d0) || !parse_ymd_days(today_ymd, d1))
        return 0;
    long long diff = (d1 - d0) % seq_len;
    if (diff < 0)
        diff += seq_len;
    return static_cast<int>(diff);
}

int CombatRuntime::calc_potion_use_count(bool is_hours_unit, int days_left, int deficit_runs) noexcept {
    if (deficit_runs <= 0)
        return 0;
    if (is_hours_unit)
        return deficit_runs; // Consume all expiring hour-based potions up to needed deficit
    int safe_days = std::max(1, days_left);
    return (2 * deficit_runs + safe_days - 1) / safe_days; // ceil(2 * count / days)
}

bool CombatRuntime::run_auto_battle_loop(TaskContext& ctx,
                                         YoloDetector& yolo,
                                         CombatScheduler& sched,
                                         const JsonVal& battle_cfg,
                                         bool in_protocol_space,
                                         const std::function<bool(const FrameBuffer&)>& extra_exit_check,
                                         double max_duration_s) {
    sched.reset();
    FrameBuffer init_fb;
    std::array<std::string, 4> team = {"?", "?", "?", "?"};
    std::optional<int> active_slot;
    if (ctx.capture(init_fb)) {
        team = detect_team_portraits(ctx, init_fb);
        active_slot = detect_current_char_index(ctx, init_fb);
    }

    std::vector<std::string> auto_seq = generate_auto_rotation(ctx.pak(), team, in_protocol_space, active_slot);
    std::size_t auto_cursor = 0;
    int consecutive_exit_frames = 0;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(std::max(10.0, max_duration_s) * 1000.0));

    while (std::chrono::steady_clock::now() < deadline) {
        if (!ctx.sleep_ms(0))
            return false;

        FrameBuffer fb;
        if (!ctx.capture(fb))
            return false;

        CombatHudSnapshot hud = analyze_combat_hud(fb.view());
        double sp_4k = compute_sp_bar_progress_4k(fb.view());
        if (sp_4k > hud.skill_points)
            hud.skill_points = sp_4k;
        if (auto cur_idx = detect_current_char_index(ctx, fb); cur_idx.has_value())
            hud.active_operator_slot = *cur_idx + 1;

        auto yolo_hits = yolo.detect(fb.view(), 0.45f, 0.45f);
        const bool battle_end_yolo = !yolo_hits.empty();
        const bool settlement_ui =
            battle_end_yolo ||
            ctx.find_feature_in_frame(fb, "restart_battle", std::nullopt, 0.76, true).found ||
            ctx.find_feature_in_frame(fb, "left_battle", std::nullopt, 0.76, true).found ||
            ctx.find_feature_in_frame(fb, "get_claim_page", std::nullopt, 0.76, true).found ||
            (extra_exit_check && extra_exit_check(fb));

        if (settlement_ui) {
            ++consecutive_exit_frames;
            if (consecutive_exit_frames >= 2) {
                ctx.log_info("连续两帧确认战斗结束条件，退出自动战斗循环");
                return true;
            }
            if (!ctx.sleep_ms(160))
                return false;
            continue;
        }
        consecutive_exit_frames = 0;

        // ActionBlockReason.TOO_FAR check: bright white warning banner in upper-center -> dodge forward + lock
        double too_far_white = calculate_color_percentage(
            fb.view(), box_ltrb(0.42, 0.22, 0.58, 0.27).to_pixels(fb.width, fb.height),
            225, 255, 225, 255, 225, 255);
        if (too_far_white > 0.68 || hud.enemy_hp_ratio <= 0.01) {
            ctx.middle_click_norm(0.50, 0.50, 80);
            if (too_far_white > 0.68)
                ctx.dodge_forward(160);
        }

        CombatDecisionSnapshot dec = sched.decide_next(hud, battle_cfg, false);
        std::string act = dec.chosen_action;

        // If default damage/auto mode is active without user fixed sequence or AST override, drive via team auto_seq
        const bool custom_ast = battle_cfg.get("启用实时条件").as_bool(false) &&
                                !battle_cfg.get("实时条件序列").as_array().empty();
        const bool custom_seq = battle_cfg.get("启用排轴").as_bool(false) &&
                                !battle_cfg.get("排轴序列").as_string().empty();
        if (!custom_ast && !custom_seq && !auto_seq.empty()) {
            std::string cand = auto_seq[auto_cursor % auto_seq.size()];
            if (cand.starts_with("ult_") && cand.size() == 5) {
                int sl = cand[4] - '1';
                if (sl >= 0 && sl < 4 && hud.ult_ready[sl]) {
                    act = cand;
                    ++auto_cursor;
                } else {
                    ++auto_cursor; // Skip unready ult without stalling rotation
                }
            } else if (cand == "e") {
                if (hud.link_ready)
                    act = "e";
                ++auto_cursor;
            } else if (cand.size() == 1 && cand[0] >= '1' && cand[0] <= '4') {
                if (hud.skill_points >= battle_cfg.get("启动技能点数").as_number(1.0) - 0.005) {
                    act = cand;
                    ++auto_cursor;
                }
            } else {
                ++auto_cursor;
            }
        }

        if (act == "e" || act == "1" || act == "2" || act == "3" || act == "4") {
            ctx.press_key(act, 140, 45);
        } else if (act.starts_with("ult_") && act.size() == 5) {
            std::string slot(1, act[4]);
            bool hold_mode = battle_cfg.get("终结技释放方式").as_string().find("长按") != std::string::npos;
            if (hold_mode) {
                ctx.device().send_key(slot, 540);
                ctx.sleep_ms(220);
            } else {
                ctx.device().key_down("lalt");
                ctx.sleep_ms(25);
                ctx.device().send_key(slot, 55);
                ctx.device().key_up("lalt");
                ctx.sleep_ms(180);
            }
        } else if (act.starts_with("sleep_")) {
            int ms = static_cast<int>(std::clamp(std::atof(act.c_str() + 6), 0.05, 5.0) * 1000.0);
            if (!ctx.sleep_ms(ms))
                return false;
        } else {
            // Normal attack weave (capped per tick so HUD re-evaluates at ~5 Hz)
            for (int c = 0; c < 2; ++c) {
                if (!ctx.click_norm(0.50, 0.50, 160))
                    return false;
            }
        }
    }
    return true;
}

void CombatRuntime::run_trigger_auto_combat_step(TaskContext& ctx,
                                                 YoloDetector& yolo,
                                                 CombatScheduler& sched,
                                                 const JsonVal& battle_cfg) {
    FrameBuffer fb;
    if (!ctx.capture(fb))
        return;
    if (!ctx.find_feature_in_frame(fb, "top_left_tab", std::nullopt, 0.76, true).found)
        return;

    CombatHudSnapshot hud = analyze_combat_hud(fb.view());
    hud.skill_points = std::max(hud.skill_points, compute_sp_bar_progress_4k(fb.view()));
    auto yolo_hits = yolo.detect(fb.view(), 0.48f, 0.45f);
    if (!yolo_hits.empty())
        return;

    CombatDecisionSnapshot dec = sched.decide_next(hud, battle_cfg, false);
    const std::string& act = dec.chosen_action;
    if (act == "e" || act == "1" || act == "2" || act == "3" || act == "4") {
        ctx.press_key(act, 60, 45);
    } else if (act.starts_with("ult_") && act.size() == 5) {
        std::string slot(1, act[4]);
        bool hold_mode = battle_cfg.get("终结技释放方式").as_string().find("长按") != std::string::npos;
        ctx.device().send_key(slot, hold_mode ? 520 : 60);
    } else {
        ctx.device().click_norm(0.50, 0.50, 0, 30);
    }
}

// ============================================================================
// 3. CombatSuite Tasks (LiaisonGift + Full Dungeon & Arena Suite + TemplateMonitor)
// ============================================================================

bool CombatSuite::try_dispatch(std::string_view class_name,
                               TaskContext& ctx,
                               YoloDetector& yolo,
                               CombatScheduler& sched,
                               const JsonVal& cfg,
                               bool& handled) {
    handled = true;
    if (class_name == "LiaisonGiftTask")
        return run_liaison_gift(ctx, cfg);
    if (class_name == "BattleTask")
        return run_battle_task(ctx, yolo, sched, cfg, false);
    if (class_name == "DailyBattleTask")
        return run_battle_task(ctx, yolo, sched, cfg, true);
    if (class_name == "WarEchoTask")
        return run_war_echo(ctx, yolo, sched, cfg, false);
    if (class_name == "DailyWarEchoTask")
        return run_war_echo(ctx, yolo, sched, cfg, true);
    if (class_name == "YingTuoTask")
        return run_ying_tuo(ctx, yolo, sched, cfg, false);
    if (class_name == "DailyYingTuoTask")
        return run_ying_tuo(ctx, yolo, sched, cfg, true);
    if (class_name == "DemoBattleTask")
        return run_demo_battle(ctx, yolo, sched, cfg);
    if (class_name == "BaiQuArenaTask")
        return run_baiqu_arena(ctx, yolo, sched, cfg);
    if (class_name == "AutoCombatTask")
        return run_auto_combat(ctx, yolo, sched, cfg);

    handled = false;
    return false;
}

bool CombatSuite::run_liaison_gift(TaskContext& ctx, const JsonVal& cfg) {
    const int gift_count = std::clamp(static_cast<int>(cfg.get("一次送礼个数").as_int(2)), 1, 20);
    const int max_tries = std::clamp(static_cast<int>(cfg.get("送礼任务最多尝试次数").as_int(2)), 1, 5);
    const std::string target_zh = cfg.get("优先送礼对象").is_string() ? cfg.get("优先送礼对象").as_string() : "庄方宜";
    const std::string target_contact_tpl = "contact_" + lookup_char_zh_to_en(ctx.pak(), target_zh);

    auto collect_and_give = [&]() -> bool {
        ctx.set_stage_banner("干员送礼 · 对话交互与赠礼");
        const NormBox dlg_choice_box = box_ltrb(0.770, 0.481, 0.799, 0.859);
        static constexpr std::string_view kGiftOpts[] = {"collect_gift", "to_give_gift"};
        MatchHit opt;
        for (int tap = 0; tap < 12; ++tap) {
            opt = ctx.wait_feature_any(kGiftOpts, dlg_choice_box, 1.2, 0.75);
            if (opt.found)
                break;
            ctx.click_norm(0.50, 0.50, 450);
        }
        if (!opt.found)
            return false;

        if (opt.name.find("collect_gift") != std::string::npos) {
            ctx.click_box(opt.box, 500);
            ctx.skip_dialog(25.0);
            ctx.press_key("f", 600);
            for (int tap = 0; tap < 8; ++tap) {
                opt = ctx.wait_feature("to_give_gift", dlg_choice_box, 1.0, 0.75);
                if (opt.found)
                    break;
                ctx.click_norm(0.50, 0.50, 400);
            }
        }
        if (opt.found && opt.name.find("to_give_gift") != std::string::npos)
            ctx.click_box(opt.box, 700);

        if (!ctx.wait_feature("map_filter_icon", box_ltrb(0.282, 0.907, 0.303, 0.937), 6.0, 0.74).found)
            return false;

        for (int i = 0; i < gift_count; ++i) {
            if (!ctx.click_norm(360.0 / 2560.0, 1150.0 / 1440.0, 260))
                return false;
        }
        if (!ctx.wait_click_feature("give_gift", box_ltrb(0.942, 0.898, 0.963, 0.937), 4.0, 0.75, 600))
            return false;
        ctx.skip_dialog(25.0);
        ctx.ensure_main(true, 40.0);
        return true;
    };

    for (int attempt = 0; attempt < max_tries; ++attempt) {
        ctx.set_stage_banner("干员送礼 · 前往帝江号中央环厅");
        if (!ctx.transfer_to_home_point(ScreenPos::kLeft, false))
            continue;

        // Wait for "舰桥" and optional "信赖" toast on left to disappear
        for (int w = 0; w < 10 && ctx.find_ocr("舰桥", ScreenPos::kLeft, true).has_value(); ++w)
            ctx.sleep_ms(400);
        for (int w = 0; w < 6 && ctx.find_ocr("信赖", ScreenPos::kLeft, true).has_value(); ++w)
            ctx.sleep_ms(350);

        for (int step = 0; step < 2; ++step) {
            ctx.hold_key_ms("w", 1000, false);
            if (ctx.find_ocr("中央环厅", ScreenPos::kLeft, true).has_value())
                break;
        }
        ctx.hold_key_ms("w", 1000, false);

        if (!ctx.ensure_map(20.0))
            continue;
        if (ctx.wait_click_feature("operator_liaison_station", std::nullopt, 4.0, 0.74, 500))
            ctx.wait_click_feature("start_follow", ScreenPos::kBottomRight, 2.5, 0.74, 450);
        ctx.press_key("m", 600);

        ctx.set_stage_banner("干员送礼 · 走向干员联络台");
        bool direct_chat = false;
        bool at_stage = false;
        for (int nav = 0; nav < 18; ++nav) {
            FrameBuffer fb;
            if (!ctx.capture(fb))
                return false;
            static constexpr std::string_view kChatIcons[] = {"chat_icon_dark", "chat_icon_2", "chat_icon"};
            for (auto ci : kChatIcons) {
                if (auto ch = ctx.find_feature_in_frame(fb, ci, std::nullopt, 0.76, true); ch.found) {
                    ctx.alt_click_box(ch.box, 600);
                    direct_chat = true;
                    break;
                }
            }
            if (direct_chat)
                break;
            if (ctx.find_feature_in_frame(fb, "liaison_stage", box_ltrb(0.653, 0.596, 0.681, 0.809), 0.75, false).found) {
                at_stage = true;
                break;
            }
            if (auto st = ctx.find_feature_in_frame(fb, "operator_liaison_station_out_map", std::nullopt, 0.70, false); st.found)
                ctx.align_x_to_center(st.box.cx());
            ctx.hold_key_ms("w", 650, false);
        }

        if (direct_chat && collect_and_give())
            return true;
        if (!at_stage)
            continue;

        ctx.set_stage_banner("干员送礼 · 联络台驻派指定干员");
        ctx.press_key("f", 700);
        const NormBox grid_roi = box_ltrb(795.0 / 1920.0, 248.0 / 1080.0, 1687.0 / 1920.0, 764.0 / 1080.0);
        MatchHit chosen;
        for (int page = 0; page < 4; ++page) {
            chosen = ctx.find_feature(target_contact_tpl, grid_roi, 0.75, true);
            if (chosen.found)
                break;
            ctx.scroll_norm(0.50, 0.50, -1, 450);
        }
        if (!chosen.found) {
            for (const auto& fallback_tpl : ctx.contact_portrait_templates()) {
                chosen = ctx.find_feature(fallback_tpl, grid_roi, 0.76, false);
                if (chosen.found)
                    break;
            }
        }
        if (!chosen.found)
            continue;

        ctx.click_box(chosen.box, 450);
        ctx.wait_click_feature("liaison_confirm", std::nullopt, 4.0, 0.75, 700);
        for (int w = 0; w < 10 && ctx.find_feature("contact_page_icon", std::nullopt, 0.75, true).found; ++w)
            ctx.sleep_ms(300);

        // Walk toward summoned operator and Alt+click chat prompt
        for (int step = 0; step < 12; ++step) {
            if (auto oh = ctx.find_ocr(target_zh, ScreenPos::kBottomRight, true); oh.has_value()) {
                ctx.alt_click_box(oh->box, 600);
                break;
            }
            static constexpr std::string_view kChatIcons[] = {"chat_icon_dark", "chat_icon_2", "chat_icon"};
            MatchHit ch = ctx.wait_feature_any(kChatIcons, std::nullopt, 0.5, 0.75);
            if (ch.found) {
                ctx.alt_click_box(ch.box, 600);
                break;
            }
            if (auto top_nm = ctx.find_ocr(target_zh, ScreenPos::kTop, false); top_nm.has_value())
                ctx.align_x_to_center(top_nm->box.cx());
            ctx.hold_key_ms("w", 500, false);
        }

        if (collect_and_give())
            return true;
    }
    return false;
}

bool CombatSuite::run_battle_task(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                  const JsonVal& cfg, bool is_daily) {
    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");
    std::string category = cfg.get("副本类型").is_string() ? cfg.get("副本类型").as_string() : "干员养成";
    std::string stage_name = cfg.get("关卡选择").is_string() ? cfg.get("关卡选择").as_string() : "钱币收集";

    // Optional date-based farming rotation ("刷本序列" + "刷体力开始日期")
    if (cfg.get("启用刷本序列").as_bool(false) && cfg.get("刷本序列").is_array()) {
        const auto& seq = cfg.get("刷本序列").as_array();
        if (!seq.empty()) {
            std::string start_d = cfg.get("刷体力开始日期").as_string();
            int idx = CombatRuntime::select_dated_sequence_index(start_d, today_ymd_string(),
                                                                 static_cast<int>(seq.size()));
            std::string entry = seq[static_cast<std::size_t>(idx)].as_string();
            auto sep = entry.find('-');
            if (sep != std::string::npos) {
                category = entry.substr(0, sep);
                stage_name = entry.substr(sep + 1);
            } else if (!entry.empty()) {
                stage_name = entry;
            }
        }
    }

    const int stage_cost = (category == "危境再现") ? 120 : 80;
    const int target_runs = is_daily ? 99 : std::clamp(static_cast<int>(cfg.get("刷取次数").as_int(3)), 1, 99);
    const bool use_potions = cfg.get("消耗限时体力药").as_bool(false);
    const bool extra_no_stamina = cfg.get("体力刷完后继续刷取次数").as_bool(false);
    const bool stand_still_only = cfg.get("仅站桩").as_bool(false);
    const std::string team_no = cfg.get("指定的队伍编号").as_string();

    if (!ctx.ensure_main())
        return false;

    // Open F8 index -> select category & stage
    ctx.set_stage_banner("副本挑战 · 打开作战索引 [" + category + " - " + stage_name + "]");
    ctx.press_key("f8", 700);
    ctx.wait_click_ocr(category, ScreenPos::kLeft, 5.0, 500);

    // Check current stamina in top-right (cur/max)
    int cur_stam = 240, max_stam = 240;
    ctx.detect_ticket_number(cur_stam, max_stam, box_ltrb(0.75, 0.0, 0.98, 0.08));
    if (cur_stam < stage_cost && use_potions) {
        if (ctx.wait_click_feature("stamina_plus_icon", box_ltrb(3490.0 / 3840.0, 0.0, 3600.0 / 3840.0, 120.0 / 2160.0),
                                   3.0, 0.72, 600)) {
            if (ctx.wait_feature("rationality_supplement_page", std::nullopt, 4.0, 0.75).found) {
                auto exp_lines = ctx.ocr_region(box_ltrb(0.20, 0.45, 0.88, 0.66), true, 0.40);
                for (const auto& ln : exp_lines) {
                    bool is_hr = ln.text.find("小时") != std::string::npos;
                    bool is_day = ln.text.find("天") != std::string::npos;
                    if (is_hr || is_day) {
                        int num = std::max(1, std::atoi(digits_only(ln.text).c_str()));
                        int use_n = CombatRuntime::calc_potion_use_count(is_hr, num, 2);
                        ctx.click_box(ln.box, 350);
                        for (int k = 1; k < use_n; ++k)
                            ctx.wait_click_feature("plus_button", ScreenPos::kBottomRight, 1.2, 0.75, 220);
                        ctx.click_confirm(4.0);
                        ctx.wait_pop_up(4.0);
                        break;
                    }
                }
                ctx.press_key("esc", 450);
            }
        }
        ctx.detect_ticket_number(cur_stam, max_stam, box_ltrb(0.75, 0.0, 0.98, 0.08));
    }

    if (cur_stam < stage_cost && !extra_no_stamina) {
        ctx.log_info("当前理智不足单次副本消耗，结束刷体力阶段");
        ctx.ensure_main();
        return true;
    }

    // Locate stage entry (template for 危境预演 or OCR scroll for others)
    bool stage_entered = false;
    if (category == "危境预演") {
        std::string tpl = "higher_order_d96";
        if (stage_name.find("辉映管") != std::string::npos) tpl = "higher_order_reflection_tube";
        else if (stage_name.find("晶格") != std::string::npos) tpl = "higher_order_lattice";
        else if (stage_name.find("拟合液") != std::string::npos) tpl = "higher_order_quadrant_liquid";
        else if (stage_name.find("纳米片") != std::string::npos) tpl = "higher_order_three_photos";
        else if (stage_name.find("涂片") != std::string::npos) tpl = "higher_order_warp_plasma_coated_slide";
        for (int s = 0; s < 4 && !stage_entered; ++s) {
            stage_entered = ctx.wait_click_feature(tpl, ScreenPos::kRight, 2.0, 0.74, 550);
            if (!stage_entered)
                ctx.scroll_norm(0.72, 0.55, -3, 400);
        }
    } else {
        for (int s = 0; s < 5 && !stage_entered; ++s) {
            stage_entered = ctx.wait_click_ocr(stage_name, ScreenPos::kRight, 2.0, 550).has_value();
            if (!stage_entered)
                ctx.scroll_norm(0.72, 0.55, -3, 400);
        }
    }
    if (!stage_entered) {
        ctx.log_warn("未在作战索引中找到目标关卡: " + stage_name);
        ctx.ensure_main();
        return false;
    }

    // Branch A: Energy Pooling world battle ("能量淤积点")
    if (category == "能量淤积点") {
        ctx.wait_click_feature("go_gather_view", ScreenPos::kBottomRight, 4.0, 0.74, 700);
        if (!ctx.to_near_transfer_point(true, {}, nullptr, "clear_page_gather"))
            return false;
        if (!ctx.wait_for_transfer_arrival(90.0))
            return false;

        for (int step = 0; step < 18; ++step) {
            if (auto trig = ctx.find_feature("trigger_gather_button", std::nullopt, 0.75, true); trig.found) {
                ctx.alt_click_box(trig.box, 600);
                break;
            }
            static constexpr std::string_view kOutIcons[] = {"gather_icon_out_map", "gather_icon_out_map2"};
            MatchHit gi = ctx.wait_feature_any(kOutIcons, std::nullopt, 0.6, 0.70);
            if (gi.found)
                ctx.align_x_to_center(gi.box.cx());
            ctx.hold_key_ms("w", 650, true);
        }

        int runs_done = 0;
        while (runs_done < target_runs && (cur_stam >= stage_cost || extra_no_stamina)) {
            if (stand_still_only) {
                if (!ctx.sleep_s(15.0))
                    return false;
            } else {
                CombatRuntime::run_auto_battle_loop(ctx, yolo, sched, battle_cfg, false, {}, 180.0);
            }
            ++runs_done;
            if (cur_stam >= stage_cost) {
                cur_stam -= stage_cost;
                ctx.wait_click_feature("battle_gather_ok", std::nullopt, 5.0, 0.74, 500);
                ctx.click_confirm(4.0);
                ctx.wait_pop_up(4.0);
            } else {
                ctx.wait_click_ocr("放弃", ScreenPos::kCenter, 5.0, 500);
                ctx.click_confirm(4.0);
            }
            if (runs_done < target_runs && (cur_stam >= stage_cost || extra_no_stamina)) {
                if (auto trig = ctx.wait_feature("trigger_gather_button", std::nullopt, 6.0, 0.74); trig.found)
                    ctx.alt_click_box(trig.box, 600);
                else
                    break;
            }
        }
        return ctx.ensure_main();
    }

    // Branch B: Protocol Space dungeon loop
    ctx.wait_click_feature("go_space", ScreenPos::kBottomRight, 4.0, 0.74, 700);

    // Optional reward tier ("高阶"/"低阶") via "自选"
    std::string tier_pref = cfg.get("奖励层级").as_string();
    if (!tier_pref.empty() && ctx.wait_click_ocr("自选", ScreenPos::kBottomRight, 2.0, 450).has_value()) {
        ctx.wait_click_ocr(tier_pref, ScreenPos::kCenter, 3.0, 400);
        ctx.safe_back_feature("double_ticket", std::nullopt, 8.0);
    }

    if (!ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.942, 0.896, 0.967, 0.938), 6.0, 0.74, 600))
        return false;

    // Optional team switch "01".."05"
    if (!team_no.empty() && team_no != "默认") {
        ctx.wait_click_ocr(team_no, box_ltrb(0.0, 968.0 / 1080.0, 650.0 / 1920.0, 1.0), 3.0, 450);
    }

    if (!ctx.wait_click_feature("give_gift", box_ltrb(0.946, 0.904, 0.970, 0.943), 6.0, 0.74, 900))
        return false;

    int runs_done = 0;
    while (runs_done < target_runs) {
        if (!wait_battle_space_ready(ctx, 60.0))
            break;
        start_touch_challenge(ctx);
        if (!CombatRuntime::run_auto_battle_loop(ctx, yolo, sched, battle_cfg, true, {}, 240.0))
            return false;

        bool spend = (cur_stam >= stage_cost);
        approach_and_claim_protocol_reward(ctx, yolo, spend);
        if (spend)
            cur_stam -= stage_cost;
        ++runs_done;

        const bool keep_going = (runs_done < target_runs) && (cur_stam >= stage_cost || extra_no_stamina);
        if (keep_going && ctx.wait_click_feature("restart_battle", std::nullopt, 6.0, 0.75, 1000)) {
            continue;
        }
        ctx.wait_click_feature("left_battle", std::nullopt, 8.0, 0.75, 1200);
        break;
    }

    return ctx.ensure_main();
}

bool CombatSuite::run_war_echo(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                               const JsonVal& cfg, bool /*is_daily*/) {
    (void)cfg;
    if (!ctx.ensure_main())
        return false;

    ctx.set_stage_banner("战争回响 · 进入周期挑战");
    ctx.press_key("f7", 700);
    static constexpr std::string_view kWarTitles[] = {"战争回响", "戰爭回響", "War Echoes"};
    if (!ctx.wait_click_ocr_any(kWarTitles, ScreenPos::kLeft, 6.0, 600).has_value()) {
        ctx.log_info("活动中心未发现战争回响入口，跳过");
        return ctx.ensure_main();
    }
    if (!ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 6.0, 0.74, 800))
        return ctx.ensure_main();

    if (!ctx.wait_feature("close", box_ltrb(0.94, 0.01, 0.98, 0.07), 8.0, 0.74).found)
        return ctx.ensure_main();

    static constexpr double kStageCardsX[3] = {0.23, 0.50, 0.77};
    static constexpr double kStageTabsX[3] = {0.10, 0.21, 0.32};
    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");

    bool in_detail = false;
    for (int stg = 0; stg < 3; ++stg) {
        if (!in_detail) {
            ctx.click_norm(kStageCardsX[stg], 0.60, 650);
            in_detail = true;
        } else {
            ctx.click_norm(kStageTabsX[stg], 0.04, 550);
        }

        // Select Hard difficulty (0.11, 0.33) and verify cyan indicator bar (0.017,0.315,0.024,0.352)
        ctx.click_until_color(0.11, 0.33, box_ltrb(0.017, 0.315, 0.024, 0.352), 0, 110, 165, 255, 175, 255, 0.55, 5);

        // Skip if 2nd star is white (0.154,0.161,0.159,0.170) or cleared medal gray (0.603,0.907,0.619,0.926)
        const bool star2_done = ctx.color_percentage(box_ltrb(0.154, 0.161, 0.159, 0.170),
                                                     210, 255, 210, 255, 210, 255, true) >= 0.65;
        const bool medal_done = ctx.color_percentage(box_ltrb(0.603, 0.907, 0.619, 0.926),
                                                     120, 185, 120, 185, 120, 185, false) >= 0.65;
        if (star2_done || medal_done) {
            ctx.log_info("战争回响第 " + std::to_string(stg + 1) + " 关已完成，跳过");
            continue;
        }

        if (!ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 5.0, 0.74, 650))
            continue;
        if (!ctx.wait_click_feature("give_gift", box_ltrb(0.944, 0.900, 0.970, 0.943), 6.0, 0.74, 1000))
            continue;

        if (!wait_battle_space_ready(ctx, 60.0, box_ltrb(0.841, 0.274, 0.880, 0.328)))
            break;

        start_touch_challenge(ctx);
        CombatRuntime::run_auto_battle_loop(
            ctx, yolo, sched, battle_cfg, true,
            [&](const FrameBuffer& f) {
                return ctx.find_feature_in_frame(f, "select_confirm", box_ltrb(0.844, 0.873, 0.875, 0.923), 0.74, false).found;
            },
            240.0);

        if (ctx.wait_feature("select_confirm", box_ltrb(0.844, 0.873, 0.875, 0.923), 8.0, 0.74).found)
            ctx.click_norm(0.906, 0.898, 1200);
        else
            ctx.click_norm(0.630, 0.918, 1200);
        in_detail = false;
        ctx.wait_feature("close", box_ltrb(0.94, 0.01, 0.98, 0.07), 15.0, 0.74);
    }

    return ctx.ensure_main();
}

bool CombatSuite::run_ying_tuo(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                               const JsonVal& cfg, bool is_daily) {
    if (!ctx.ensure_main())
        return false;

    bool hardship_pending = false;
    if (cfg.get("⭐领取影拓丰碑奖励").as_bool(true) || is_daily) {
        ctx.set_stage_banner("影拓丰碑 · 检查活动丰碑奖励");
        ctx.press_key("f7", 700);
        if (ctx.wait_click_ocr("丰碑", ScreenPos::kLeft, 5.0, 600).has_value()) {
            const NormBox top_card = box_ltrb(0.62, 0.30, 0.99, 0.48);
            double red_pct = ctx.color_percentage(top_card, 185, 255, 20, 95, 20, 95, true);
            if (red_pct >= 0.04) {
                ctx.click_norm(0.80, 0.39, 550);
                ctx.wait_pop_up(5.0);
            }
            hardship_pending = ctx.find_ocr("苦难", box_ltrb(0.62, 0.30, 0.99, 0.85), true).has_value();
            double dark_unfinished = ctx.color_percentage(top_card, 15, 55, 15, 55, 15, 55, false);
            if (is_daily && red_pct < 0.04 && dark_unfinished < 0.25 && !hardship_pending) {
                ctx.log_info("影拓丰碑奖励均已领取，按日常策略跳过挑战");
                return ctx.ensure_main();
            }
        }
        ctx.ensure_main();
    }

    ctx.set_stage_banner("影拓丰碑 · 进入常驻丰碑列表");
    ctx.press_key("f8", 700);
    bool found_ent = false;
    for (int tab = 0; tab < 6; ++tab) {
        if (ctx.wait_click_feature("yingtuo_entrance", std::nullopt, 1.5, 0.75, 700)) {
            found_ent = true;
            break;
        }
        ctx.press_key("e", 400);
    }
    if (!found_ent || !ctx.wait_feature("yingtuo_monument", box_ltrb(0.002, 0.750, 0.990, 0.783), 8.0, 0.74).found)
        return ctx.ensure_main();

    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");

    // Scan poster columns for gray normal-stage progress bars
    for (int page = 0; page < 4; ++page) {
        static constexpr double kPosterCols[4] = {0.16, 0.39, 0.62, 0.85};
        for (double col_x : kPosterCols) {
            if (page == 0 && col_x >= 0.31 && !is_daily) {
                // Check leftmost poster first, then remaining columns
            }
            NormBox bar_box = box_ltrb(col_x - 0.07, 0.71, col_x + 0.07, 0.745);
            double gray_bar = ctx.color_percentage(bar_box, 95, 165, 95, 165, 95, 165, true);
            if (gray_bar < 0.22)
                continue;

            ctx.click_norm(col_x, 0.725, 650);
            if (!ctx.wait_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 4.0, 0.74).found)
                continue;

            auto uncleared = ctx.find_features("yingtuo_not_cleared_icon",
                                               box_ltrb(0.033, 0.133, 0.058, 0.778), 0.75, 6, true);
            for (const auto& st : uncleared) {
                ctx.click_box(st.box, 450);
                // Ensure hardship mode is OFF (title in 0.60,0.08,0.85,0.14 should NOT contain "苦难")
                if (ctx.find_ocr("苦难", box_ltrb(0.60, 0.08, 0.85, 0.14), true).has_value())
                    ctx.click_norm(0.776, 0.918, 450);

                if (!ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 4.0, 0.74, 600))
                    continue;
                if (!ctx.wait_click_feature("give_gift", box_ltrb(0.944, 0.900, 0.970, 0.943), 6.0, 0.74, 900))
                    continue;
                if (wait_battle_space_ready(ctx, 60.0)) {
                    start_touch_challenge(ctx);
                    CombatRuntime::run_auto_battle_loop(ctx, yolo, sched, battle_cfg, true, {}, 240.0);
                    ctx.wait_click_feature("left_battle", std::nullopt, 10.0, 0.74, 1200);
                    ctx.wait_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 15.0, 0.74);
                }
            }
            ctx.safe_back_feature("yingtuo_monument", box_ltrb(0.002, 0.750, 0.990, 0.783), 10.0);
        }
        ctx.scroll_norm(0.50, 0.50, -5, 500);
    }

    // Hardship participation mission: enter leftmost poster with hardship ON, then evacuate immediately!
    if (hardship_pending) {
        ctx.set_stage_banner("影拓丰碑 · 完成苦难参与任务并撤离");
        ctx.click_norm(0.15, 0.45, 650);
        if (ctx.wait_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 5.0, 0.74).found) {
            if (!ctx.find_ocr("苦难", box_ltrb(0.60, 0.08, 0.85, 0.14), true).has_value())
                ctx.click_norm(0.729, 0.918, 450);
            if (ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.934, 0.881, 0.977, 0.965), 4.0, 0.74, 600) &&
                ctx.wait_click_feature("give_gift", box_ltrb(0.944, 0.900, 0.970, 0.943), 6.0, 0.74, 900)) {
                if (wait_battle_space_ready(ctx, 60.0)) {
                    ctx.press_key("esc", 600);
                    ctx.click_confirm(5.0);
                }
            }
        }
    }

    return ctx.ensure_main();
}

bool CombatSuite::run_demo_battle(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                  const JsonVal& cfg) {
    const bool once_double = cfg.get("单次双倍奖励").as_bool(false) || cfg.get("启用双倍").as_bool(true);
    if (!ctx.ensure_main())
        return false;
    if (!ctx.to_model_area("武陵"))
        return false;

    if (ctx.find_feature("daily_demo_enter", std::nullopt, 0.76, true).found) {
        ctx.log_info("武陵演武日常次数已耗尽，跳过");
        return ctx.ensure_main();
    }
    if (!ctx.wait_click_feature("demo_left_time", box_ltrb(0.146, 0.094, 0.179, 0.898), 4.0, 0.74, 550))
        return ctx.ensure_main();
    if (!ctx.wait_click_feature("view_location", std::nullopt, 4.0, 0.75, 700))
        return ctx.ensure_main();
    if (!ctx.to_near_transfer_point(true, {}, nullptr, "clear_page_demo_battle"))
        return ctx.ensure_main();
    if (!ctx.wait_for_transfer_arrival(90.0))
        return false;

    ctx.set_stage_banner("日常演武 · 前往演武终端");
    bool entered_terminal = false;
    for (int step = 0; step < 18; ++step) {
        if (auto ent = ctx.find_feature("enter_demo", box_ltrb(0.653, 0.574, 0.679, 0.817), 0.75, true); ent.found) {
            ctx.alt_click_box(ent.box, 800);
            entered_terminal = true;
            break;
        }
        if (auto df = ctx.find_feature("demographic_follow", std::nullopt, 0.70, false); df.found)
            ctx.align_x_to_center(df.box.cx());
        ctx.hold_key_ms("w", 650, true);
    }
    if (!entered_terminal)
        return ctx.ensure_main();

    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");
    for (int round = 0; round < 3; ++round) {
        if (!ctx.wait_feature("demo_random_button", std::nullopt, 8.0, 0.74).found &&
            !ctx.find_feature("start_demo", std::nullopt, 0.74, true).found) {
            break;
        }

        int cur_lv = 0;
        for (int refresh = 0; refresh < 3; ++refresh) {
            if (auto tip = ctx.find_feature("demo_level_tip", box_ltrb(0.089, 0.597, 0.840, 0.649), 0.72, true); tip.found)
                cur_lv = TaskContext::calc_demo_draw_level(tip.box.cx(), ctx.frame_width());
            if (cur_lv > 5)
                break;
            if (!ctx.wait_click_feature("demo_random_button", std::nullopt, 2.5, 0.74, 500))
                break;
            if (refresh == 2)
                ctx.click_confirm(2.5);
            ctx.sleep_ms(900);
            if (auto tip = ctx.find_feature("demo_level_tip", box_ltrb(0.089, 0.597, 0.840, 0.649), 0.72, true); tip.found)
                cur_lv = TaskContext::calc_demo_draw_level(tip.box.cx(), ctx.frame_width());
            if ((refresh == 2 && cur_lv >= 8) || once_double)
                ctx.wait_click_feature("demo_double_open", std::nullopt, 1.5, 0.74, 300);
        }

        if (!ctx.wait_click_feature("start_demo", std::nullopt, 5.0, 0.74, 650))
            break;
        if (!ctx.wait_click_feature("give_gift", box_ltrb(0.944, 0.900, 0.969, 0.941), 6.0, 0.74, 900))
            break;

        CombatRuntime::run_auto_battle_loop(ctx, yolo, sched, battle_cfg, true, {}, 240.0);
        if (round + 1 < 3 && ctx.wait_click_feature("restart_battle", std::nullopt, 8.0, 0.74, 1000))
            continue;
        ctx.wait_click_feature("left_battle", std::nullopt, 6.0, 0.74, 1000);
        break;
    }

    return ctx.ensure_main();
}

bool CombatSuite::run_baiqu_arena(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                  const JsonVal& cfg) {
    int count = static_cast<int>(cfg.get("刷取次数").as_int(cfg.get("挑战次数").as_int(1)));
    count = std::clamp(count, 1, 999);
    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");
    ctx.device().bring_to_front();

    auto is_draw_page = [&](const FrameBuffer& fb) -> bool {
        double cyan = calculate_color_percentage(
            fb.view(), box_ltrb(0.87, 0.74, 0.90, 0.78).to_pixels(fb.width, fb.height),
            0, 149, 151, 255, 201, 255);
        if (cyan > 0.50)
            return true;
        if (CombatRuntime::count_arena_cards(fb.view()) != 5)
            return false;
        double start_white = calculate_color_percentage(
            fb.view(), box_ltrb(0.81, 0.89, 0.86, 0.94).to_pixels(fb.width, fb.height),
            231, 255, 231, 255, 231, 255);
        return start_white > 0.90;
    };

    auto detect_arena_state = [&](FrameBuffer& fb) -> std::string {
        if (!ctx.capture(fb))
            return "";
        if (ctx.find_feature_in_frame(fb, "skip_dialog_confirm", box_ltrb(0.66, 0.78, 0.72, 0.86), 0.74, false).found)
            return "next";
        if (ctx.find_feature_in_frame(fb, "give_gift", box_ltrb(0.84, 0.90, 0.86, 0.94), 0.74, false).found)
            return "final";
        if (is_draw_page(fb))
            return "draw";
        if (ctx.find_feature_in_frame(fb, "give_gift", box_ltrb(0.944, 0.900, 0.969, 0.941), 0.74, false).found)
            return "team";
        if (ctx.find_feature_in_frame(fb, "close", box_ltrb(0.84, 0.30, 0.88, 0.35), 0.74, false).found)
            return "mechanics";
        if (ctx.find_feature_in_frame(fb, "battle_space_left", std::nullopt, 0.75, true).found)
            return "space";
        if (!ctx.find_feature_in_frame(fb, "esc", std::nullopt, 0.78, true).found) {
            static constexpr std::string_view kArenaTitles[] = {"演武", "Arena"};
            if (auto t = ctx.find_ocr_any(kArenaTitles, box_ltrb(0.0, 0.15, 0.25, 0.90), false);
                t.has_value() && t->box.x < fb.width * 0.12) {
                return "activity";
            }
        }
        return "";
    };

    for (int round_idx = 0; round_idx < count; ++round_idx) {
        FrameBuffer fb;
        std::string state = detect_arena_state(fb);
        if (state.empty()) {
            if (!ctx.ensure_main())
                return false;
            ctx.press_key("f7", 800);
            for (int w = 0; w < 15 && state.empty(); ++w) {
                ctx.sleep_ms(300);
                state = detect_arena_state(fb);
            }
        }

        bool finished_one = false;
        for (int phase = 0; phase < 12; ++phase) {
            if (state == "activity") {
                static constexpr std::string_view kArenaTitles[] = {"演武", "Arena"};
                if (auto t = ctx.find_ocr_any(kArenaTitles, box_ltrb(0.0, 0.15, 0.25, 0.90), true); t.has_value())
                    ctx.click_box(t->box, 550);
                if (ctx.wait_feature("transfer_go", box_ltrb(0.90, 0.88, 1.0, 0.96), 8.0, 0.74).found)
                    ctx.click_norm(0.90, 0.92, 900);
            } else if (state == "draw") {
                for (int draw = 0; draw < 5; ++draw) {
                    if (!ctx.capture(fb) || !is_draw_page(fb))
                        break;
                    int cards = CombatRuntime::count_arena_cards(fb.view());
                    if (cards >= 5 || CombatRuntime::is_arena_over_ten(fb.view()))
                        break;
                    ctx.click_norm(0.95, 0.76, 850);
                }
                ctx.click_norm(0.86, 0.915, 800);
            } else if (state == "team") {
                ctx.click_norm(0.90, 0.92, 1200);
            } else if (state == "mechanics" || state == "space") {
                wait_battle_space_ready(ctx, 60.0, box_ltrb(0.84, 0.30, 0.88, 0.35));
                start_touch_challenge(ctx);
                CombatRuntime::run_auto_battle_loop(
                    ctx, yolo, sched, battle_cfg, true,
                    [&](const FrameBuffer& f) {
                        return ctx.find_feature_in_frame(f, "skip_dialog_confirm", box_ltrb(0.66, 0.78, 0.72, 0.86), 0.74, false).found ||
                               ctx.find_feature_in_frame(f, "give_gift", box_ltrb(0.84, 0.90, 0.86, 0.94), 0.74, false).found;
                    },
                    240.0);
            } else if (state == "next") {
                ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.66, 0.78, 0.72, 0.86), 5.0, 0.74, 900);
            } else if (state == "final") {
                ctx.wait_click_feature("give_gift", box_ltrb(0.84, 0.90, 0.86, 0.94), 5.0, 0.74, 1500);
                finished_one = true;
                break;
            } else {
                break;
            }

            state.clear();
            for (int w = 0; w < 25 && state.empty(); ++w) {
                if (!ctx.sleep_ms(400))
                    return false;
                state = detect_arena_state(fb);
            }
        }
        if (!finished_one)
            return false;
        ctx.log_info("百趣演武已完成 " + std::to_string(round_idx + 1) + "/" + std::to_string(count) + " 局");
    }
    return ctx.ensure_main();
}

bool CombatSuite::run_auto_combat(TaskContext& ctx, YoloDetector& yolo, CombatScheduler& sched,
                                  const JsonVal& /*cfg*/) {
    JsonVal battle_cfg = ctx.store().get_global_config("Battle Config");
    return CombatRuntime::run_auto_battle_loop(ctx, yolo, sched, battle_cfg, false, {}, 300.0);
}

} // namespace okef
