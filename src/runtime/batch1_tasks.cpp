#include "batch1_tasks.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

namespace okef {

namespace {

bool array_has_option(const JsonVal& cfg, std::string_view key, std::string_view option, bool fallback_if_missing = true) {
    const JsonVal* arr = cfg.find(key);
    if (!arr || !arr->is_array())
        return fallback_if_missing;
    for (const auto& item : arr->as_array()) {
        if (item.is_string() && item.as_string() == option)
            return true;
    }
    return false;
}

RectI clamp_rect_to_frame(RectI r, int fw, int fh) noexcept {
    int x0 = std::clamp(r.x, 0, std::max(0, fw - 1));
    int y0 = std::clamp(r.y, 0, std::max(0, fh - 1));
    int x1 = std::clamp(r.x + r.w, x0 + 1, std::max(1, fw));
    int y1 = std::clamp(r.y + r.h, y0 + 1, std::max(1, fh));
    return {x0, y0, x1 - x0, y1 - y0};
}

} // namespace

bool Batch1Tasks::try_dispatch(std::string_view class_name, TaskContext& ctx, const JsonVal& cfg, bool& handled) {
    handled = true;
    if (class_name == "TestStartGame")
        return run_test_start_game(ctx, cfg);
    if (class_name == "HomePointTask")
        return run_home_point(ctx, cfg);
    if (class_name == "MailTask")
        return run_mail(ctx, cfg);
    if (class_name == "CraftWeaponTask")
        return run_craft_weapon(ctx, cfg);
    if (class_name == "DailyRewardTask")
        return run_daily_reward(ctx, cfg);
    if (class_name == "ActivityRewardTask")
        return run_activity_reward(ctx, cfg);
    if (class_name == "BoatOrganizeTask")
        return run_boat_organize(ctx, cfg);
    if (class_name == "BoatHarvestTask")
        return run_boat_harvest(ctx, cfg);
    if (class_name == "CreditCollectTask")
        return run_credit_collect(ctx, cfg);
    if (class_name == "CreditShopTask")
        return run_credit_shop(ctx, cfg);
    if (class_name == "MatrixCleanTask" || class_name == "MatrixCleanOnceTask")
        return run_matrix_clean(ctx, cfg);
    if (class_name == "WarehouseTransferTask")
        return run_warehouse_transfer(ctx, cfg);
    if (class_name == "DemoDrawTask")
        return run_demo_draw(ctx, cfg);
    if (class_name == "AutoPickTask")
        return run_trigger_auto_pick(ctx, cfg);
    if (class_name == "AutoInteractionTask" || class_name == "AutoSkipDialogTask")
        return run_trigger_auto_interaction(ctx, cfg);

    handled = false;
    return false;
}

bool Batch1Tasks::run_trigger_auto_pick(TaskContext& ctx, const JsonVal& cfg) {
    if (!cfg.get("_enabled").as_bool(true))
        return false;
    const bool skip_producible = cfg.get("屏蔽可量产植物").as_bool(true);

    if (!ctx.in_combat_world(true))
        return false;

    bool picked_any = false;
    for (int iter = 0; iter < 6; ++iter) {
        MatchHit f_btn = ctx.find_feature("pick_f", std::nullopt, 0.78, iter > 0);
        if (!f_btn.found)
            break;

        const int fw = ctx.frame_width();
        const int fh = ctx.frame_height();
        const RectI b = f_btn.box;
        const RectI text_zone = clamp_rect_to_frame(
            {b.x + 6 * b.w, b.y - b.h, 13 * b.w, 13 * b.h}, fw, fh);

        auto lines = ctx.ocr().recognize(ctx.last_frame().view(), text_zone, 0.45);
        std::vector<std::string> candidate_texts;
        bool has_whitelist = false;
        bool hit_blocked = false;

        for (const auto& ln : lines) {
            if (ln.text.empty())
                continue;
            if (AutoPickRules::should_skip_pick(ln.text, skip_producible)) {
                hit_blocked = true;
                continue;
            }
            candidate_texts.push_back(ln.text);
            if (AutoPickRules::is_whitelisted(ln.text))
                has_whitelist = true;
        }

        if (candidate_texts.empty() || (hit_blocked && !has_whitelist))
            break;

        if (has_whitelist) {
            ctx.press_key("f", 200, 35);
            picked_any = true;
            continue;
        }

        // Non-talk white-icon ratio filter (1:1 port of AutoPickTask.py icon_zone check)
        const RectI icon_zone = clamp_rect_to_frame(
            {b.x + static_cast<int>(std::llround(3.3 * b.w)),
             b.y - static_cast<int>(std::llround(0.2 * b.h)),
             static_cast<int>(std::llround(1.8 * b.w)),
             static_cast<int>(std::llround(1.85 * b.h))},
            fw, fh);

        double max_white = calculate_color_percentage(ctx.last_frame().view(), icon_zone, 230, 255, 230, 255, 230, 255);
        if (max_white < 0.10 && ctx.sleep_ms(140)) {
            FrameBuffer fb2;
            if (ctx.capture(fb2)) {
                max_white = std::max(
                    max_white,
                    calculate_color_percentage(fb2.view(), icon_zone, 230, 255, 230, 255, 230, 255));
            }
        }
        if (max_white < 0.10) {
            int taps = std::clamp(static_cast<int>(candidate_texts.size()), 1, 4);
            for (int t = 0; t < taps; ++t)
                ctx.press_key("f", 180, 35);
            picked_any = true;
        } else {
            break;
        }
    }
    return picked_any;
}

bool Batch1Tasks::run_trigger_auto_interaction(TaskContext& ctx, const JsonVal& cfg) {
    if (!cfg.get("_enabled").as_bool(true))
        return false;
    const bool auto_skip = cfg.get("自动跳过剧情").as_bool(true);
    const bool auto_tp = cfg.get("自动点击传送").as_bool(true);

    FrameBuffer fb;
    if (!ctx.capture(fb))
        return false;

    bool acted = false;
    if (auto_skip) {
        if (ctx.find_feature_in_frame(fb, "skip_dialog_esc", std::nullopt, 0.78, true).found) {
            ctx.press_key("esc", 300);
            ctx.click_confirm(3.0);
            return true;
        }
        if (ctx.find_feature_in_frame(fb, "baker_icon", std::nullopt, 0.78, true).found ||
            ctx.find_feature_in_frame(fb, "baker_page_icon", std::nullopt, 0.78, true).found) {
            if (auto bc = ctx.find_feature("baker_click", std::nullopt, 0.76, false); bc.found) {
                ctx.click_box(bc.box, 400);
                acted = true;
            }
            if (auto sp = ctx.find_feature("sentence_part_feature", std::nullopt, 0.76, true); sp.found) {
                ctx.click_box(sp.box, 400);
                acted = true;
            }
            constexpr NormBox kEndTalkBox = box_ltrb(1294.0 / 1920.0, 806.0 / 1080.0, 1412.0 / 1920.0, 860.0 / 1080.0);
            if (auto end_hit = ctx.find_ocr("结束会话", kEndTalkBox, true); end_hit.has_value()) {
                ctx.click_box(end_hit->box, 400);
                acted = true;
            }
            if (acted)
                return true;
        }
    }

    if (auto_tp) {
        if (ctx.find_feature_in_frame(fb, "in_map", box_ltrb(0.027, 0.531, 0.051, 0.896), 0.76, false).found) {
            if (auto tp_go = ctx.find_feature_in_frame(fb, "transfer_go", std::nullopt, 0.76, true); tp_go.found) {
                ctx.click_box(tp_go.box, 450);
                return true;
            }
        }
    }
    return acted;
}

bool Batch1Tasks::run_test_start_game(TaskContext& ctx, const JsonVal& cfg) {
    ctx.set_stage_banner("启动游戏并进入主页");
    GameWindowInfo gw = ctx.device().refresh_game_window();
    if (!gw.connected()) {
        std::string err;
        if (!ctx.device().launch_game(L"", &err)) {
            ctx.log_warn(err);
            return false;
        }
        ctx.log_info("已拉起游戏进程，等待窗口就绪...");
        const auto win_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);
        while (std::chrono::steady_clock::now() < win_deadline) {
            if (!ctx.sleep_ms(1000))
                return false;
            gw = ctx.device().refresh_game_window();
            if (gw.connected())
                break;
        }
        if (!gw.connected()) {
            ctx.log_warn("等待 Endfield.exe 窗口超时");
            return false;
        }
    }

    if (!ctx.ensure_main(true, 120.0))
        return false;

    const int stay_sec = std::clamp(static_cast<int>(cfg.get("回到主页后等待的时间").as_int(15)), 0, 600);
    ctx.log_info("已进入游戏主界面，保持等待 " + std::to_string(stay_sec) + " 秒");
    if (!ctx.sleep_s(stay_sec))
        return false;

    if (cfg.get("Exit After Task").as_bool(true)) {
        ctx.log_info("执行任务后自动关闭游戏");
        ctx.device().close_game(false);
    }
    return true;
}

bool Batch1Tasks::run_home_point(TaskContext& ctx, const JsonVal&) {
    ctx.set_stage_banner("传送到帝江号右侧传送点");
    return ctx.transfer_to_home_point(ScreenPos::kRight, false);
}

bool Batch1Tasks::run_mail(TaskContext& ctx, const JsonVal&) {
    ctx.set_stage_banner("收取邮件与暂存区");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("k", 800);
    constexpr NormBox kClaimMailBox = box_ltrb(0.0, 0.88, 0.25, 0.95);
    if (!ctx.wait_click_ocr("收取", kClaimMailBox, 5.0, 500).has_value()) {
        ctx.log_info("当前无待收取邮件");
        ctx.press_key("esc", 500);
        return ctx.ensure_main();
    }

    ctx.wait_pop_up(6.0);

    if (auto stash = ctx.wait_ocr("暂存区", ScreenPos::kTopLeft, 3.5); stash.has_value()) {
        int cy = std::min(ctx.frame_height() - 10,
                          stash->box.cy() + static_cast<int>(std::llround(0.25 * ctx.frame_height())));
        ctx.click_px(stash->box.cx(), cy, 550);
        if (ctx.wait_click_ocr("全部领取", ScreenPos::kCenter, 5.0, 500).has_value())
            ctx.wait_pop_up(6.0);
    }

    return ctx.ensure_main();
}

bool Batch1Tasks::run_craft_weapon(TaskContext& ctx, const JsonVal&) {
    ctx.set_stage_banner("装备制造 · 独立装备");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("esc", 800);
    if (!ctx.wait_click_ocr("装备", ScreenPos::kRight, 5.0, 700).has_value()) {
        ctx.log_warn("终端右侧未找到「装备」入口");
        return ctx.ensure_main();
    }

    constexpr NormBox kTopHalfBar = box_ltrb(0.0, 0.0, 0.5, 80.0 / 1080.0);
    ctx.wait_click_ocr("独立", kTopHalfBar, 5.0, 500);

    constexpr NormBox kConfirmBtnBox = box_ltrb(0.938, 0.902, 0.964, 0.941);
    if (ctx.wait_click_feature("select_confirm", kConfirmBtnBox, 5.0, 0.75, 550)) {
        ctx.wait_pop_up(8.0);
        ctx.log_info("已完成一次装备制造");
    } else {
        ctx.log_warn("未检测到可制造确认按钮（可能材料不足）");
    }
    return ctx.ensure_main();
}

bool Batch1Tasks::run_daily_reward(TaskContext& ctx, const JsonVal&) {
    ctx.set_stage_banner("日常奖励与通行证领取");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("f8", 850);
    if (ctx.wait_click_ocr("日常", ScreenPos::kTop, 5.0, 500).has_value()) {
        ctx.wait_click_ocr("领取", ScreenPos::kRight, 3.5, 500);
        if (auto gift = ctx.find_feature("claim_gift", ScreenPos::kLeft, 0.78, true); gift.found) {
            ctx.click_box(gift.box, 500);
            ctx.wait_pop_up(6.0);
        }
    }

    if (ctx.wait_click_ocr("前往", ScreenPos::kBottomRight, 3.5, 700).has_value()) {
        if (ctx.wait_click_ocr("通行证任务", ScreenPos::kTop, 5.0, 500).has_value()) {
            constexpr NormBox kBpTaskTabs = box_ltrb(0.12, 0.33, 0.31, 0.80);
            auto tabs = ctx.ocr_region(kBpTaskTabs, true);
            for (const auto& t : tabs) {
                if (t.text.find("任务") != std::string::npos) {
                    ctx.click_box(t.box, 400);
                    ctx.wait_click_ocr("键领取", ScreenPos::kBottom, 2.0, 450);
                }
            }
        }

        if (ctx.wait_click_ocr("通行证奖励", ScreenPos::kTop, 4.0, 500).has_value()) {
            if (ctx.wait_click_ocr("领取", ScreenPos::kBottom, 2.5, 500).has_value())
                ctx.wait_pop_up(6.0);
        }

        ctx.press_key("esc", 600);
        if (ctx.wait_ocr("武器补给", ScreenPos::kTopRight, 2.0).has_value()) {
            ctx.press_key("esc", 450);
            ctx.wait_click_ocr("取消", ScreenPos::kFull, 4.0, 400);
            if (ctx.wait_ocr("是否取消", ScreenPos::kCenter, 2.0).has_value())
                ctx.click_confirm(3.0);
        }
    }
    return ctx.ensure_main();
}

bool Batch1Tasks::run_activity_reward(TaskContext& ctx, const JsonVal& cfg) {
    const bool do_weekly = array_has_option(cfg, "⭐活动奖励", "周常奖励", true);
    const bool do_scratch = array_has_option(cfg, "⭐活动奖励", "刮刮乐", true);
    const bool do_sanity = array_has_option(cfg, "⭐活动奖励", "理智补给", true);
    if (!do_weekly && !do_scratch && !do_sanity)
        return true;

    ctx.set_stage_banner("活动中心奖励领取");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("f7", 950);

    if (do_weekly) {
        if (ctx.wait_click_ocr("每周事务", ScreenPos::kLeft, 5.0, 550).has_value()) {
            if (ctx.wait_click_feature("week_task_collect", ScreenPos::kTopRight, 3.5, 0.76, 500))
                ctx.wait_pop_up(4.0);
            if (ctx.wait_click_feature("week_reward_collect", ScreenPos::kBottomRight, 3.5, 0.76, 500))
                ctx.wait_pop_up(6.0);
        }
    }

    if (do_scratch) {
        constexpr NormBox kScratchNavCol = box_ltrb(0.089, 0.130, 0.176, 0.983);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(18);
        bool on_scratch = false;
        while (std::chrono::steady_clock::now() < deadline) {
            if (ctx.find_feature("in_scratch_card_page", std::nullopt, 0.76, true).found) {
                on_scratch = true;
                break;
            }
            if (auto ic = ctx.find_feature("scratch_card_icon", kScratchNavCol, 0.75, false); ic.found)
                ctx.click_box(ic.box, 500);
            else if (!ctx.scroll_norm(0.13, 0.55, -3, 450))
                break;
        }
        if (on_scratch && ctx.wait_click_feature("start_scratch_card", std::nullopt, 4.0, 0.76, 450)) {
            if (ctx.wait_feature("scratching_icon", std::nullopt, 5.0, 0.75).found) {
                ctx.device().drag_scan_area(box_ltrb(0.218, 0.376, 0.787, 0.700), 6, 170);
                ctx.wait_pop_up(8.0);
                ctx.log_info("已完成活动刮刮乐");
            }
        }
    }

    if (do_sanity) {
        static constexpr std::string_view kSanityNames[] = {"理智补给", "危机筹备"};
        if (ctx.wait_click_ocr_any(kSanityNames, ScreenPos::kLeft, 3.0, 550).has_value()) {
            constexpr NormBox kSanityClaimBox = box_ltrb(0.894, 0.648, 0.995, 0.991);
            if (ctx.wait_click_ocr("领取", kSanityClaimBox, 4.0, 500).has_value())
                ctx.wait_pop_up(6.0);
        }
    }

    return ctx.ensure_main();
}

bool Batch1Tasks::run_boat_organize(TaskContext& ctx, const JsonVal& cfg) {
    const bool do_store = cfg.get("⭐帝江号一键存放").as_bool(false);
    const bool do_craft = cfg.get("⭐简易制作").as_bool(true);
    if (!do_store && !do_craft)
        return true;

    ctx.set_stage_banner("帝江号一键存放与简易制作");
    if (!ctx.transfer_to_home_point(ScreenPos::kLeft, true))
        return false;

    ctx.press_key("b", 750);
    if (do_store) {
        constexpr NormBox kStoreBox = box_ltrb(0.64, 0.705, 0.69, 0.735);
        ctx.wait_click_ocr("存放", kStoreBox, 4.5, 450);
    }
    if (do_craft) {
        if (ctx.wait_click_feature("make_simply_entrance", std::nullopt, 5.0, 0.76, 550)) {
            if (ctx.wait_click_ocr("可", ScreenPos::kLeft, 4.0, 450).has_value()) {
                constexpr NormBox kMaxCraftBtn = box_ltrb(0.938, 0.902, 0.964, 0.941);
                if (ctx.wait_click_feature("to_max_produce_num", kMaxCraftBtn, 4.0, 0.76, 450))
                    ctx.wait_pop_up(6.0);
            }
        }
    }
    return ctx.ensure_main();
}

bool Batch1Tasks::run_boat_harvest(TaskContext& ctx, const JsonVal& cfg) {
    const bool do_clue = array_has_option(cfg, "⭐帝江号收菜", "收集线索", true);
    const bool do_help = array_has_option(cfg, "⭐帝江号收菜", "使用制造舱助力", true);

    ctx.set_stage_banner("帝江号收菜与舱室助力");
    if (!ctx.enter_home_room_list(8.0))
        return false;

    constexpr NormBox kQuickHarvestBox = box_ltrb(1627.0 / 1920.0, 178.0 / 1080.0, 1703.0 / 1920.0, 332.0 / 1080.0);
    ctx.wait_click_feature("clue_collect_icon", kQuickHarvestBox, 2.2, 0.76, 450);
    if (ctx.wait_click_feature("products_collect_icon", kQuickHarvestBox, 2.2, 0.76, 450))
        ctx.wait_pop_up(6.0);

    constexpr NormBox kRoomListBox = box_ltrb(0.10, 561.0 / 861.0, 0.90, 0.92);

    auto apply_room_help = [&](bool is_reception) {
        if (!ctx.wait_click_feature("can_use_help", box_ltrb(0.890, 0.011, 0.941, 0.074), 2.5, 0.76, 450))
            return;
        if (is_reception) {
            auto portraits = ctx.contact_portrait_templates();
            int picked = 0;
            FrameBuffer fb;
            if (ctx.capture(fb)) {
                for (const auto& tpl : portraits) {
                    auto hit = ctx.find_feature_in_frame(fb, tpl, box_ltrb(0.30, 0.0, 1.0, 1.0), 0.77, false);
                    if (hit.found) {
                        ctx.click_box(hit.box, 350);
                        if (++picked >= 2)
                            break;
                    }
                }
            }
            ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.818, 0.787, 0.865, 0.861), 3.0, 0.76, 450);
        } else {
            if (ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.818, 0.787, 0.865, 0.861), 3.0, 0.76, 450)) {
                ctx.wait_click_feature("max_icon", box_ltrb(0.699, 0.654, 0.732, 0.719), 2.5, 0.76, 350);
                ctx.click_confirm(3.0);
            }
        }
    };

    if (do_help) {
        auto initial_rooms = ctx.find_features("make_room", kRoomListBox, 0.76, 6, true);
        for (std::size_t idx = 0; idx < initial_rooms.size(); ++idx) {
            auto cur_rooms = ctx.find_features("make_room", kRoomListBox, 0.76, 6, true);
            if (idx >= cur_rooms.size())
                break;
            ctx.click_box(cur_rooms[idx].box, 600);
            apply_room_help(false);
            ctx.safe_back_feature("operation_report_icon", std::nullopt, 12.0);
        }

        if (ctx.wait_click_feature("exchange_room", kRoomListBox, 3.0, 0.76, 600)) {
            apply_room_help(true);
            ctx.safe_back_feature("operation_report_icon", std::nullopt, 12.0);
        }
    }

    if (do_clue) {
        if (ctx.wait_click_feature("exchange_room", kRoomListBox, 4.0, 0.76, 650)) {
            ctx.wait_click_feature("to_max_produce_num", box_ltrb(0.550, 0.885, 0.573, 0.920), 2.0, 0.76, 400);
            if (ctx.wait_click_feature("receive_clue_enter", ScreenPos::kRight, 3.5, 0.76, 500)) {
                ctx.wait_click_feature("all_receive", std::nullopt, 3.0, 0.76, 450);
                ctx.press_key("esc", 450);
            }

            constexpr NormBox kClueBoardBox = box_ltrb(
                1390.0 / 3840.0 - 0.300, 450.0 / 2160.0,
                3360.0 / 3840.0 - 0.300, 1330.0 / 2160.0);
            for (int slot = 1; slot <= 7; ++slot) {
                std::string icon_name = "clue_" + std::to_string(slot) + "_icon";
                if (auto empty_slot = ctx.find_feature(icon_name, kClueBoardBox, 0.76, true); empty_slot.found) {
                    ctx.click_box(empty_slot.box, 400);
                    ctx.wait_click_ocr("的线索", ScreenPos::kTopRight, 2.2, 400);
                }
            }

            if (ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.371, 0.770, 0.397, 0.811), 2.0, 0.76, 450))
                ctx.wait_pop_up(6.0);
        }
    }

    return ctx.ensure_main();
}

bool Batch1Tasks::run_credit_collect(TaskContext& ctx, const JsonVal& cfg) {
    const bool only_grow_room = cfg.get("尝试仅收培育室").as_bool(true);

    ctx.set_stage_banner("信用交易所与好友拜访助力");
    if (!ctx.ensure_main())
        return false;

    // 1. Collect daily credits from Credit Exchange
    ctx.press_key("f5", 850);
    if (ctx.wait_click_ocr("信用交易所", ScreenPos::kTop, 5.0, 500).has_value()) {
        static constexpr std::string_view kCollectCredit[] = {"收取信用", "无待领取信用"};
        if (auto hit = ctx.wait_click_ocr_any(kCollectCredit, ScreenPos::kBottomLeft, 6.0, 500);
            hit.has_value() && hit->text.find("收取信用") != std::string::npos) {
            ctx.wait_pop_up(6.0);
        }
    }

    // 2. Friend ship visits (up to 15 visits, max 5 info exchanges & 5 production assists)
    if (!ctx.ensure_main())
        return false;
    ctx.press_key("esc", 750);
    if (!ctx.wait_click_ocr("好友", ScreenPos::kRight, 6.0, 850).has_value()) {
        ctx.log_warn("未在终端找到「好友」入口");
        return ctx.ensure_main();
    }

    int left_exchange = 5;
    int left_help = 5;
    bool already_in_friend_boat = false;
    constexpr NormBox kFriendActionCol = box_ltrb(3400.0 / 3840.0, 301.0 / 2160.0, 3692.0 / 3840.0, 1883.0 / 2160.0);
    constexpr NormBox kFriendRoomsBox = box_ltrb(0.10, 561.0 / 861.0, 0.90, 0.92);

    for (int visit = 0; visit < 15 && (left_exchange > 0 || left_help > 0); ++visit) {
        if (!already_in_friend_boat) {
            MatchHit target_btn{};
            for (int scroll_try = 0; scroll_try < 7; ++scroll_try) {
                if (left_exchange > 0)
                    target_btn = ctx.find_feature("can_exchange_info_icon", kFriendActionCol, 0.76, true);
                if (!target_btn.found && left_help > 0)
                    target_btn = ctx.find_feature("can_help_icon", kFriendActionCol, 0.76, !left_exchange);
                if (target_btn.found)
                    break;
                if (!ctx.scroll_norm(0.5, 0.5, -4, 450))
                    return false;
            }
            if (!target_btn.found)
                break;

            ctx.click_box(target_btn.box, 450);
            ctx.click_confirm(2.5);
            if (!ctx.wait_feature("left_button", std::nullopt, 45.0, 0.75).found) {
                ctx.log_warn("进入好友帝江号等待超时");
                break;
            }
        }

        ctx.sleep_ms(1800);
        ctx.device().send_key("y", 45);
        ctx.sleep_ms(750);

        if (left_exchange > 0 && ctx.wait_click_feature("info_exchange", kFriendRoomsBox, 2.5, 0.76, 550))
            --left_exchange;

        if (left_help > 0) {
            if (only_grow_room)
                ctx.scroll_norm(0.5, 0.75, -8, 450);
            auto assists = ctx.find_features("assist_friend", kFriendRoomsBox, 0.76, 6, true);
            if (!assists.empty()) {
                const RectI pick_box = only_grow_room ? assists.back().box : assists.front().box;
                ctx.click_box(pick_box, 550);
                --left_help;
            }
        }

        ctx.safe_back_feature("left_button", std::nullopt, 10.0);
        if ((left_exchange > 0 || left_help > 0) &&
            ctx.find_feature("next_person", std::nullopt, 0.76, true).found) {
            ctx.press_key("tab", 2400);
            already_in_friend_boat = true;
        } else {
            already_in_friend_boat = false;
            static constexpr std::string_view kFriendPageHdr[] = {"好友列表", "添加好友", "好友"};
            if (!ctx.safe_back_ocr(kFriendPageHdr, ScreenPos::kTopLeft, 15.0))
                break;
        }
    }

    return ctx.ensure_main();
}

bool Batch1Tasks::run_credit_shop(TaskContext& ctx, const JsonVal& cfg) {
    const int reserve_credit = std::max(0, static_cast<int>(cfg.get("信用商店保留信用").as_int(300)));

    ctx.set_stage_banner("信用商店自动采购");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("f5", 850);
    if (!ctx.wait_click_ocr("信用", ScreenPos::kTopRight, 6.0, 750).has_value()) {
        ctx.log_warn("采购中心右上未找到「信用」商店页签");
        return ctx.ensure_main();
    }

    int cur_credit = 0, dummy_cap = 0;
    ctx.detect_ticket_number(cur_credit, dummy_cap);

    auto buy_card = [&](RectI card_box, bool enforce_reserve) -> bool {
        ctx.click_box(card_box, 450);
        constexpr NormBox kPriceBox = box_ltrb(1510.0 / 1920.0, 750.0 / 1080.0, 1660.0 / 1920.0, 810.0 / 1080.0);
        int price = 160;
        auto plines = ctx.ocr_region(kPriceBox, true, 0.40);
        for (const auto& ln : plines) {
            if (TaskContext::parse_price_int(ln.text, price))
                break;
        }
        if (cur_credit > 0 && (price > cur_credit || (enforce_reserve && (cur_credit - price < reserve_credit)))) {
            ctx.press_key("esc", 350);
            return false;
        }
        constexpr NormBox kBuyConfirmBox = box_ltrb(0.816, 0.788, 0.855, 0.841);
        if (ctx.wait_click_feature("skip_dialog_confirm", kBuyConfirmBox, 2.5, 0.76, 450)) {
            ctx.wait_pop_up(5.0);
            cur_credit = std::max(0, cur_credit - price);
            ctx.detect_ticket_number(cur_credit, dummy_cap);
            return true;
        }
        ctx.press_key("esc", 350);
        return false;
    };

    static constexpr int kRefreshCosts[4] = {80, 120, 160, 201};
    for (int round = 0; round <= 4; ++round) {
        // 1. High-priority items: weapon_quota & orobertyl
        for (std::string_view prio : {std::string_view("weapon_quota"), std::string_view("orobertyl")}) {
            auto hits = ctx.find_features(prio, std::nullopt, 0.77, 4, true);
            for (const auto& h : hits)
                buy_card(h.box, false);
        }

        // 2. Super-discount tags ("99" / "95")
        constexpr NormBox kDiscountRow = box_ltrb(120.0 / 1920.0, 156.0 / 1080.0, 1815.0 / 1920.0, 211.0 / 1080.0);
        auto tags = ctx.ocr_region(kDiscountRow, true, 0.45);
        for (const auto& tg : tags) {
            if (tg.text.find("99") != std::string::npos || tg.text.find("95") != std::string::npos) {
                RectI card_click{tg.box.x, tg.box.y + static_cast<int>(0.12 * ctx.frame_height()),
                                 tg.box.w, std::max(24, tg.box.h)};
                buy_card(card_click, false);
            }
        }

        if (round < 4 && cur_credit - kRefreshCosts[round] > std::max(210, reserve_credit)) {
            if (ctx.wait_click_feature("credit_shop_refresh", std::nullopt, 2.2, 0.76, 400)) {
                ctx.click_confirm(2.5);
                ctx.detect_ticket_number(cur_credit, dummy_cap);
                continue;
            }
        }
        break;
    }

    // 3. Buy remaining affordable items above reserve_credit
    for (int sweep = 0; sweep < 10 && cur_credit > reserve_credit; ++sweep) {
        auto avail = ctx.find_features("credit_can_buy", std::nullopt, 0.76, 8, true);
        if (avail.empty())
            break;
        if (!buy_card(avail.front().box, true))
            break;
    }

    return ctx.ensure_main();
}

bool Batch1Tasks::run_matrix_clean(TaskContext& ctx, const JsonVal&) {
    ctx.set_stage_banner("贵重品库基质自动清理");
    if (!ctx.ensure_main())
        return false;

    ctx.press_key("n", 850);
    // Click Matrix tab until yellow indicator bar is active
    ctx.click_until_color(0.379, 0.018, box_ltrb(0.374, 0.010, 0.384, 0.025),
                          220, 255, 200, 255, 0, 90, 0.75, 6);

    for (int batch = 0; batch < 20; ++batch) {
        if (!ctx.find_feature("matrix_dismantle_exit", std::nullopt, 0.76, true).found) {
            ctx.click_norm(0.259, 0.930, 550);
        }
        if (ctx.find_feature("matrix_empty_icon", box_ltrb(0.25, 0.45, 0.50, 0.56), 0.76, true).found) {
            ctx.log_info("基质列表已清空");
            break;
        }
        if (!ctx.wait_click_feature("matrix_quick_add", std::nullopt, 3.5, 0.76, 450))
            break;

        // First-time quick-add rarity filter modal
        if (auto go = ctx.find_feature("transfer_go", box_ltrb(0.78, 0.72, 0.86, 0.80), 0.75, true); go.found) {
            static constexpr std::pair<double, double> kFilterSwatches[4] = {
                {0.27, 0.355}, {0.48, 0.355}, {0.69, 0.355}, {0.27, 0.505}
            };
            for (auto [sx, sy] : kFilterSwatches) {
                ctx.click_until_color(sx, sy, box_ltrb(sx - 0.006, sy - 0.010, sx + 0.006, sy + 0.010),
                                      140, 255, 140, 255, 140, 255, 0.50, 3);
            }
            ctx.click_box(go.box, 450);
        }

        if (!ctx.wait_click_feature("skip_dialog_confirm", box_ltrb(0.55, 0.75, 1.0, 0.98), 3.0, 0.76, 450))
            break;
        ctx.click_confirm(3.0);
        ctx.wait_pop_up(6.0);
    }

    ctx.wait_click_feature("matrix_dismantle_exit", std::nullopt, 1.5, 0.76, 350);
    return ctx.ensure_main();
}

bool Batch1Tasks::run_warehouse_transfer(TaskContext& ctx, const JsonVal& cfg) {
    const std::string from_wh = cfg.get("发货仓库").is_string() ? cfg.get("发货仓库").as_string() : "valley4";
    const std::string to_wh = cfg.get("收货仓库").is_string() ? cfg.get("收货仓库").as_string() : "wuling";
    const std::string item_zh = cfg.get("物品").is_string() ? cfg.get("物品").as_string() : "蓝铁矿";
    const int rounds = std::clamp(static_cast<int>(cfg.get("转移轮次").as_int(10)), 1, 200);

    if (from_wh == to_wh || item_zh.empty()) {
        ctx.log_warn("发货仓库与收货仓库相同或物品为空，已跳过转移");
        return false;
    }

    const std::string cat_icon = ctx.lookup_warehouse_category_en(item_zh) + "_icon";
    const std::string_view item_en = ZhEnData::translate_item_en(item_zh);

    ctx.set_stage_banner("仓库物品跨区转移 · " + item_zh);
    if (!ctx.transfer_to_home_point(ScreenPos::kLeft, true))
        return false;
    ctx.press_key("b", 750);

    auto switch_warehouse = [&](std::string_view wh_key) -> bool {
        const bool want_wuling = (wh_key == "wuling");
        const std::string_view hdr_kw = want_wuling ? "武陵" : "谷地";
        const std::string_view opt_kw = want_wuling ? "武陵" : "四号谷地";

        if (ctx.find_ocr(hdr_kw, box_ltrb(0.15, 0.18, 0.28, 0.225), true).has_value())
            return true;
        if (!ctx.wait_click_ocr("仓库切换", box_ltrb(0.47, 0.175, 0.55, 0.22), 4.0, 450).has_value())
            return false;
        if (!ctx.wait_click_ocr(opt_kw, box_ltrb(0.40, 0.35, 0.75, 0.65), 4.0, 450).has_value())
            return false;
        if (!ctx.wait_click_ocr("确认", box_ltrb(0.78, 0.78, 0.86, 0.84), 4.0, 450).has_value())
            return false;
        ctx.wait_ocr("已连接", ScreenPos::kBottomRight, 8.0);
        ctx.press_key("esc", 500);
        return true;
    };

    int completed = 0;
    for (int r = 0; r < rounds; ++r) {
        if (!switch_warehouse(from_wh))
            break;
        ctx.wait_click_feature(cat_icon, ScreenPos::kLeft, 3.0, 0.74, 400);

        constexpr NormBox kGridBox = box_ltrb(0.12, 0.30, 0.55, 0.68);
        RectI item_box{};
        for (int s = 0; s < 5; ++s) {
            if (!item_en.empty()) {
                auto th = ctx.find_feature(item_en, kGridBox, 0.76, true);
                if (th.found) {
                    item_box = th.box;
                    break;
                }
            }
            if (auto oh = ctx.find_ocr(item_zh, kGridBox, item_en.empty()); oh.has_value()) {
                item_box = oh->box;
                break;
            }
            if (!ctx.scroll_norm(0.33, 0.50, -2, 400))
                return false;
        }
        if (item_box.empty()) {
            ctx.log_info("发货仓库未找到更多「" + item_zh + "」，结束转移");
            break;
        }

        ctx.ctrl_click_box(item_box, 450);
        if (!switch_warehouse(to_wh))
            break;
        if (ctx.wait_click_ocr("存放", box_ltrb(0.64, 0.705, 0.69, 0.735), 4.5, 450).has_value()) {
            ctx.click_confirm(1.8);
            ++completed;
        }
    }

    ctx.log_info("跨区仓库转移完成 " + std::to_string(completed) + " 轮");
    return ctx.ensure_main();
}

bool Batch1Tasks::run_demo_draw(TaskContext& ctx, const JsonVal& cfg) {
    const int max_restarts = std::clamp(static_cast<int>(cfg.get("最多重开次数").as_int(30)), 1, 500);
    constexpr NormBox kLevelBarBox = box_ltrb(0.120, 0.724, 0.803, 0.750);

    auto read_level = [&](int& lv_out) -> bool {
        auto tip = ctx.find_feature("level_tip", kLevelBarBox, 0.72, true);
        if (!tip.found)
            return false;
        lv_out = TaskContext::calc_demo_draw_level(tip.box.cx(), ctx.frame_width());
        return true;
    };

    ctx.set_stage_banner("演算自动抽牌刷满级");
    for (int attempt = 1; attempt <= max_restarts; ++attempt) {
        if (!ctx.ensure_main())
            return false;
        ctx.press_key("f", 750);
        if (!ctx.wait_feature("demo_random_button", std::nullopt, 5.0, 0.75).found) {
            ctx.log_warn("未检测到演算随机抽牌界面 demo_random_button");
            return false;
        }

        int cur_lv = 0;
        read_level(cur_lv);
        int down_count = 0;
        int diff_penalty_sum = 0;
        bool aborted_round = false;

        for (int draw = 0; draw < 5; ++draw) {
            if (!ctx.wait_click_feature("demo_random_button", std::nullopt, 4.0, 0.75, 950)) {
                aborted_round = true;
                break;
            }
            int new_lv = cur_lv;
            if (read_level(new_lv)) {
                int diff = new_lv - cur_lv;
                if (diff < 0) {
                    ++down_count;
                    diff += 11;
                }
                diff_penalty_sum += std::max(0, 5 - diff);
                cur_lv = new_lv;
                if (diff_penalty_sum > 4 && draw < 4) {
                    aborted_round = true;
                    break;
                }
            }
        }

        if (!aborted_round && down_count == 1 && cur_lv == 10) {
            ctx.log_info("第 " + std::to_string(attempt) + " 轮演算抽牌达成满级 (down=1, lv=10)！");
            return true;
        }

        ctx.wait_click_ocr("放弃", ScreenPos::kBottomLeft, 4.0, 450);
        ctx.click_confirm(3.0);
    }

    ctx.log_warn("已达最多重开次数仍未刷出满级牌组");
    return false;
}

} // namespace okef
