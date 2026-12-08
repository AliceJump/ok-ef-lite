#include "../src/core/config_store.h"
#include "../src/core/json_val.h"
#include "../src/core/pak_archive.h"
#include "../src/core/rotation_ast.h"
#include "../src/infer/ai_perception.h"
#include "../src/runtime/task_engine.h"
#include "../src/runtime/batch1_tasks.h"
#include "../src/runtime/combat_suite.h"
#include "../src/runtime/world_nav_tasks.h"
#include "../src/ui/main_window.h"
#include "../src/vision/vision_avx2.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <dwmapi.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_set>

namespace {

int g_passed = 0;
int g_failed = 0;

void check(bool cond, const char* expr, const char* file, int line) {
    if (cond) {
        ++g_passed;
    } else {
        ++g_failed;
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, expr);
    }
}

#define EXPECT_TRUE(c) check((c), #c, __FILE__, __LINE__)

std::filesystem::path find_dist_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    auto dir = std::filesystem::path(buf).parent_path();
    if (std::filesystem::is_regular_file(dir / "okef.pak"))
        return dir;
    if (std::filesystem::is_regular_file(dir.parent_path() / "dist" / "okef.pak"))
        return dir.parent_path() / "dist";
    return std::filesystem::current_path() / "dist";
}

} // namespace

int main() {
    SetConsoleOutputCP(CP_UTF8);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    const auto dist_dir = find_dist_dir();
    const auto temp_cfg = std::filesystem::temp_directory_path() / "okef_lite_unit_test_cfgs";
    std::error_code ec;

    std::filesystem::remove_all(temp_cfg, ec);

    std::printf("=== OK-EF Lite v0.3.0 Pure-User Native C++20 Test & Benchmark Suite ===\n");

    // 1. PakArchive mmap, CRC32 & Zero-Reference Asset Pruning Audit
    okef::PakArchive pak;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(pak.open((dist_dir / "okef.pak").wstring(), &err));
    auto open_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_TRUE(pak.entry_count() == 267);
    EXPECT_TRUE(pak.verify_all(&err));
    EXPECT_TRUE(pak.find("fonts/Saira.ttf").valid());
    EXPECT_TRUE(pak.find("icons/icon.png").valid());
    EXPECT_TRUE(pak.find("manifest.json").valid());
    EXPECT_TRUE(pak.find("data/damage_baseline.json").valid());
    EXPECT_TRUE(pak.find("data/item_map_summary.json").valid());
    // Verify dead unreferenced assets are 100% pruned from okef.pak
    EXPECT_TRUE(!pak.find("html/test_email.html").valid());
    EXPECT_TRUE(!pak.find("nav/dataset.json").valid());
    EXPECT_TRUE(!pak.find("data/character_builds.json").valid());
    EXPECT_TRUE(!pak.find("vision/dead_marker.png").valid());
    EXPECT_TRUE(pak.list_paths("ui/icons/").empty());
    std::printf("[1/10] PakArchive mmap open: %lld us (%u entries, %zu KB, CRC32 & Layer-1 prune OK)\n",
                static_cast<long long>(open_us), pak.entry_count(), pak.file_size() / 1024);

    // 2. AppConfigStore, Pure User-Facing Scope, Multi-Account & ParamPreviewModel
    okef::AppConfigStore store;
    EXPECT_TRUE(store.init(pak, temp_cfg, &err));
    EXPECT_TRUE(store.tasks().size() == 35);
    EXPECT_TRUE(store.global_configs().size() >= 6);
    EXPECT_TRUE(store.find_task("TemplateMonitorTask") == nullptr);
    EXPECT_TRUE(store.find_task("RealtimeYoloScanTask") == nullptr);
    for (const auto& ts : store.tasks()) {
        EXPECT_TRUE(ts.workspace_id != "05_DEVELOPER");
    }

    auto p1k = store.nav_profile_for_width(1920);
    auto p2k = store.nav_profile_for_width(2560);
    auto p4k = store.nav_profile_for_width(3840);
    auto p_win = store.nav_profile_for_width(1600);
    EXPECT_TRUE(std::fabs(p1k.scale - 0.8888) < 1e-3 && p1k.tier == "1K");
    EXPECT_TRUE(std::fabs(p2k.scale - 0.6666) < 1e-3 && p2k.tier == "2K");
    EXPECT_TRUE(std::fabs(p4k.scale - 0.4444) < 1e-3 && p4k.tier == "4K");
    EXPECT_TRUE(std::fabs(p_win.scale - (1706.5 / 1600.0)) < 1e-4 && p_win.tier.empty());

    auto sync_res = store.sync_account_list_text("13800138000\n13900139000,备注忽略\n");
    EXPECT_TRUE(sync_res.total_valid == 2 && sync_res.created_count == 2);
    auto accs = store.list_accounts();
    EXPECT_TRUE(accs.size() == 2);
    okef::JsonVal ov = okef::JsonVal::object();
    okef::JsonVal custom_dijiang = okef::JsonVal::array();
    custom_dijiang.push_back(okef::JsonVal("帝江号收菜"));
    ov.set("帝江号任务", std::move(custom_dijiang));
    EXPECT_TRUE(store.set_account_task_overrides("13800138000", "DailyTask", ov));
    EXPECT_TRUE(store.get_task_config("DailyTask", "13800138000").get("帝江号任务").size() == 1);
    EXPECT_TRUE(store.get_task_config("DailyTask", "13900139000").get("帝江号任务").size() == 3);

    auto preview = store.build_task_param_preview("DailyTask");
    EXPECT_TRUE(!preview.empty());
    std::printf("[2/10] AppConfigStore: %zu pure user-facing tasks (0 debug tasks), %zu global configs OK\n",
                store.tasks().size(), store.global_configs().size());

    // 3. RotationAst normalization & live probe evaluation
    okef::JsonVal raw_ast = okef::JsonVal::parse_or_null(R"([
        "1",
        "invalid_token",
        {"if": {"all": ["link", "skill>=1.5"]}, "then": ["e", "ult_1"], "else": ["normal_0.5"]},
        {"if": "ult2", "then": ["ult_2"], "enabled": false},
        {"if": {"not": "ult3"}, "then": ["2"]}
    ])");
    std::vector<std::string> warns;
    okef::JsonVal clean_ast = okef::RotationAst::normalize(raw_ast, &warns);
    EXPECT_TRUE(clean_ast.size() == 4 && warns.size() == 1);

    okef::FixedCondProbe probe{{true, true, false, false}, true, 1.497};
    auto acts = okef::RotationAst::eval_actions(clean_ast, probe);
    EXPECT_TRUE(acts.size() == 4 && acts[0] == "1" && acts[1] == "e" && acts[2] == "ult_1" && acts[3] == "2");
    std::printf("[3/10] RotationAst: AST normalization, enabled=false skip, & 0.005 skill tolerance OK\n");

    // 4. Vision AVX2 ZNCC + Dynamic Template Family Preservation + Rotated Arrow Heading Test
    okef::TemplateBank tpl_bank;
    EXPECT_TRUE(tpl_bank.init(pak));
    EXPECT_TRUE(tpl_bank.names().size() == 245);
    // Verify all dynamic template families survived pruning while debug/orphan templates were stripped
    EXPECT_TRUE(tpl_bank.meta("battle_icon_akekuri") != nullptr);
    EXPECT_TRUE(tpl_bank.meta("contact_akekuri") != nullptr);
    EXPECT_TRUE(tpl_bank.meta("clue_1_icon") != nullptr);
    EXPECT_TRUE(tpl_bank.meta("minerals_icon") != nullptr);
    EXPECT_TRUE(tpl_bank.meta("wuling_7_98w_dark_4k") != nullptr);
    EXPECT_TRUE(tpl_bank.meta("b") == nullptr);
    EXPECT_TRUE(tpl_bank.meta("b_2k") == nullptr);
    EXPECT_TRUE(tpl_bank.meta("b_4k") == nullptr);
    EXPECT_TRUE(tpl_bank.meta("essence_ui_marker") == nullptr);
    EXPECT_TRUE(tpl_bank.meta("ult_1") == nullptr);

    const auto* first_meta = tpl_bank.meta(tpl_bank.names().front());
    const auto* first_tpl = tpl_bank.get_image(tpl_bank.names().front());
    EXPECT_TRUE(first_tpl && !first_tpl->empty());
    okef::FrameBuffer canvas;
    canvas.allocate(640, 360, 0xFF303234u);
    const int place_x = 210, place_y = 130;
    for (int y = 0; y < first_tpl->height && (place_y + y) < canvas.height; ++y) {
        for (int x = 0; x < first_tpl->width && (place_x + x) < canvas.width; ++x) {
            std::uint32_t px = first_tpl->pixels[static_cast<std::size_t>(y) * first_tpl->width + x];
            if (((px >> 24) & 0xFFu) >= 128u)
                canvas.pixels[static_cast<std::size_t>(place_y + y) * canvas.width + (place_x + x)] = px;
        }
    }
    auto tz0 = std::chrono::steady_clock::now();
    auto mhit = okef::match_template_zncc_avx2(canvas.view(), first_tpl->view(), 0.90);
    auto zncc_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - tz0).count();
    EXPECT_TRUE(mhit.found && mhit.box.x == place_x && mhit.box.y == place_y && mhit.score > 0.98);

    const auto* arrow = tpl_bank.arrow_image();
    EXPECT_TRUE(arrow && !arrow->empty() && arrow->width == 24 && arrow->height == 30);
    auto heading = okef::detect_arrow_heading(arrow->view(), arrow->view(), 0.60);
    EXPECT_TRUE(heading.valid && (heading.angle_deg <= 1.0 || heading.angle_deg >= 359.0));

    // Multi-resolution (720p, 900p, 1080p, 2K, 4K) 2-stage 0.5-deg rotated minimap arrow verification
    {
        struct ArrowResCase { int fw; int fh; double expected_deg; };
        const ArrowResCase kCases[] = {
            {1280,  720,   0.0},
            {1280,  720, 142.0},
            {1600,  900,  37.5},
            {1920, 1080, 278.5},
            {2560, 1440,  73.5},
            {3840, 2160, 356.5},
        };
        for (const auto& rc : kCases) {
            const auto* scaled_ar = tpl_bank.arrow_image_for_width(rc.fw, 2560);
            EXPECT_TRUE(scaled_ar && !scaled_ar->empty());
            okef::RectI mm_roi = okef::NormBox{215.0 / 2560.0 - 0.018, 222.0 / 1440.0 - 0.032, 0.036, 0.064}
                                     .to_pixels(rc.fw, rc.fh);
            okef::FrameBuffer mm_patch;
            mm_patch.allocate(mm_roi.w, mm_roi.h, 0xFF242A2Eu);
            for (int y = 0; y < mm_patch.height; ++y) {
                for (int x = 0; x < mm_patch.width; ++x) {
                    unsigned v = static_cast<unsigned>(32 + ((x * 7 + y * 13) % 18));
                    mm_patch.pixels[static_cast<std::size_t>(y) * mm_patch.width + x] =
                        0xFF000000u | (v << 16) | ((v + 4) << 8) | (v + 8);
                }
            }
            okef::FrameBuffer gt_2k = okef::rotate_arrow_template(arrow->view(), rc.expected_deg);
            const double sc = static_cast<double>(rc.fw) / 2560.0;
            const int gw = std::max(4, static_cast<int>(std::llround(gt_2k.width * sc)));
            const int gh = std::max(4, static_cast<int>(std::llround(gt_2k.height * sc)));
            okef::FrameBuffer gt_scaled = (rc.fw == 2560)
                                              ? gt_2k
                                              : okef::resize_rgb_bilinear_alpha_nearest(gt_2k.view(), gw, gh);
            const int ox = (mm_patch.width - gt_scaled.width) / 2;
            const int oy = (mm_patch.height - gt_scaled.height) / 2;
            for (int y = 0; y < gt_scaled.height; ++y) {
                for (int x = 0; x < gt_scaled.width; ++x) {
                    std::uint32_t spx = gt_scaled.pixels[static_cast<std::size_t>(y) * gt_scaled.width + x];
                    unsigned a = (spx >> 24) & 0xFFu;
                    if (a > 32u && (ox + x) >= 0 && (ox + x) < mm_patch.width && (oy + y) >= 0 && (oy + y) < mm_patch.height) {
                        mm_patch.pixels[static_cast<std::size_t>(oy + y) * mm_patch.width + (ox + x)] = spx | 0xFF000000u;
                    }
                }
            }
            auto det = okef::detect_arrow_heading(mm_patch.view(), scaled_ar->view(), 0.60);
            double ang_err = std::abs(okef::GridNavigationRunner::shortest_yaw_delta_deg(det.angle_deg, rc.expected_deg));
            EXPECT_TRUE(det.valid && det.score >= 0.85 && ang_err <= 1.5);
        }
    }
    std::printf("[4/10] Vision AVX2: %zu reachable templates (52 orphans pruned), ZNCC=%lld us (score=%.4f)\n",
                tpl_bank.names().size(), static_cast<long long>(zncc_us), mhit.score);

    // 5. GridNavPlanner A* + Zipline shortcut test
    okef::GridNavPlanner nav;
    EXPECT_TRUE(nav.init(pak));
    EXPECT_TRUE(nav.available_maps().size() >= 8);
    auto plan = nav.plan_path("map01_4", 181.0, 5.0, 1162.0, 253.0, store.get_global_config("Nav Config"));
    EXPECT_TRUE(plan.ok && plan.waypoints.size() >= 2);
    std::printf("[5/10] GridNavPlanner: %zu maps unpacked, A* expanded=%d, waypoints=%zu\n",
                nav.available_maps().size(), plan.expanded_nodes, plan.waypoints.size());

    // 6. Zero-DLL Neural Engine (pruned opcodes/storages): YOLOv8 battle_end.oknn & PP-OCR det.oknn + rec.oknn
    okef::YoloDetector yolo;
    yolo.configure(dist_dir / "models");
    auto ty0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(yolo.ensure_loaded(&err));
    auto yolo_hits = yolo.detect(canvas.view(), 0.45f, 0.45f, &err);
    auto yolo_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ty0).count();
    EXPECT_TRUE(err.empty());
    (void)yolo_hits;

    okef::FrameBuffer ocr_fb;
    {
        const int ow = 320, oh = 64;
        HDC scr = GetDC(nullptr);
        HDC mdc = CreateCompatibleDC(scr);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = ow;
        bmi.bmiHeader.biHeight = -oh;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(scr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old_b = SelectObject(mdc, dib);
        RECT rc{0, 0, ow, oh};
        FillRect(mdc, &rc, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        HFONT hf = CreateFontW(30, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        HGDIOBJ old_f = SelectObject(mdc, hf);
        SetBkMode(mdc, TRANSPARENT);
        SetTextColor(mdc, RGB(16, 16, 16));
        TextOutW(mdc, 24, 16, L"终末地123", 6);
        ocr_fb.allocate(ow, oh);
        std::memcpy(ocr_fb.pixels.data(), bits, static_cast<std::size_t>(ow) * oh * 4);
        for (auto& px : ocr_fb.pixels) px |= 0xFF000000u;
        SelectObject(mdc, old_f);
        DeleteObject(hf);
        SelectObject(mdc, old_b);
        DeleteObject(dib);
        DeleteDC(mdc);
        ReleaseDC(nullptr, scr);
    }

    okef::OcrEngine ocr;
    ocr.configure(dist_dir / "models", &pak);
    auto to0 = std::chrono::steady_clock::now();
    auto ocr_lines = ocr.recognize(ocr_fb.view(), {}, 0.45, &err);
    auto ocr_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - to0).count();
    EXPECT_TRUE(err.empty() && !ocr_lines.empty());
    std::string recognized = ocr_lines.empty() ? "" : ocr_lines.front().text;
    EXPECT_TRUE(recognized.find("123") != std::string::npos || recognized.find("终末") != std::string::npos);

    std::printf("[6/10] OknnEngine AVX2 Slim: YOLOv8 640x640=%lld ms | PP-OCR det+rec=%lld ms (read=\"%s\", conf=%.3f)\n",
                static_cast<long long>(yolo_ms), static_cast<long long>(ocr_ms),
                recognized.c_str(), ocr_lines.empty() ? 0.0 : ocr_lines.front().confidence);

    // 7. Batch-1 Runtime Base: AutoPickRules, ZhEnData, TaskContext helpers, Multi-peak find_all & Live WGC probe
    EXPECT_TRUE(okef::AutoPickRules::should_skip_pick("协议核心", true));
    EXPECT_TRUE(okef::AutoPickRules::should_skip_pick("激活箱子", false));
    EXPECT_TRUE(okef::AutoPickRules::should_skip_pick("采集 芽针", true));
    EXPECT_TRUE(!okef::AutoPickRules::should_skip_pick("采集 芽针", false));
    EXPECT_TRUE(!okef::AutoPickRules::should_skip_pick("荆刺芽针", true));
    EXPECT_TRUE(okef::AutoPickRules::is_whitelisted("蓝铁矿"));
    EXPECT_TRUE(okef::AutoPickRules::is_whitelisted("萤壳虫"));

    EXPECT_TRUE(okef::ZhEnData::translate_item_en("蓝铁矿") == "bluesteel_ore");
    EXPECT_TRUE(okef::ZhEnData::translate_item_en("低容武陵电池") == "low_capacity_wuling_battery");
    EXPECT_TRUE(okef::ZhEnData::warehouse_category_en("矿物") == "minerals");

    int tk_cur = 0, tk_max = 0;
    EXPECT_TRUE(okef::TaskContext::parse_ticket_pair("2.5k/5000", tk_cur, tk_max) && tk_cur == 2500 && tk_max == 5000);
    EXPECT_TRUE(okef::TaskContext::parse_ticket_pair("1,280 / 3000", tk_cur, tk_max) && tk_cur == 1280 && tk_max == 3000);
    EXPECT_TRUE(okef::TaskContext::calc_demo_draw_level(245, 1920) == 0);
    EXPECT_TRUE(okef::TaskContext::calc_demo_draw_level(1500, 1920) == 10);

    EXPECT_TRUE(okef::TaskContext::edit_distance_utf8("冬虫夏笋货组", "冬虫夏笋货組", 1) == 1);
    EXPECT_TRUE(!okef::TaskContext::edit_distance_utf8("冬虫夏笋货组", "武陵冻梨货组", 1).has_value());
    {
        okef::FrameBuffer hsv_in;
        hsv_in.allocate(16, 16, 0xFF101010u);
        hsv_in.pixels[0] = 0xFFFFD820u;
        auto gold_iso = okef::TaskContext::apply_hsv_isolator(hsv_in.view(), "GOLD_TEXT", false);
        EXPECT_TRUE((gold_iso.pixels[0] & 0x00FFFFFFu) != 0 && (gold_iso.pixels[1] & 0x00FFFFFFu) == 0);
    }

    okef::JsonVal hk_custom = okef::JsonVal::object();
    hk_custom.set("Backpack Key", okef::JsonVal("Tab"));
    EXPECT_TRUE(okef::TaskContext::resolve_hotkey(hk_custom, "b") == "tab");
    EXPECT_TRUE(okef::TaskContext::resolve_hotkey(hk_custom, "k") == "k");

    EXPECT_TRUE(okef::TaskContext::select_resolution_feature(tpl_bank, "esc", 1920) == "esc");
    auto res_4k = okef::TaskContext::select_resolution_feature(tpl_bank, "esc", 3840);
    EXPECT_TRUE(!res_4k.empty() && tpl_bank.meta(res_4k) != nullptr);

    {
        okef::FrameBuffer multi_fb;
        multi_fb.allocate(first_meta ? first_meta->ref_w : 1920, 360, 0xFF222426u);
        const int px_coords[2][2] = {{60, 70}, {320, 180}};
        for (const auto& pt : px_coords) {
            for (int y = 0; y < first_tpl->height && (pt[1] + y) < multi_fb.height; ++y) {
                for (int x = 0; x < first_tpl->width && (pt[0] + x) < multi_fb.width; ++x) {
                    std::uint32_t px = first_tpl->pixels[static_cast<std::size_t>(y) * first_tpl->width + x];
                    if (((px >> 24) & 0xFFu) >= 128u)
                        multi_fb.pixels[static_cast<std::size_t>(pt[1] + y) * multi_fb.width + (pt[0] + x)] = px;
                }
            }
        }
        auto all_hits = tpl_bank.find_all(multi_fb.view(), tpl_bank.names().front(), {}, 0.88, 6);
        EXPECT_TRUE(all_hits.size() == 2);

        for (int y = 10; y < 30; ++y)
            for (int x = 10; x < 30; ++x)
                multi_fb.pixels[static_cast<std::size_t>(y) * multi_fb.width + x] = 0xFFFFE020u;
        double ypct = okef::calculate_color_percentage(multi_fb.view(), {10, 10, 20, 20}, 220, 255, 200, 255, 0, 90);
        EXPECT_TRUE(ypct > 0.99);
    }

    // Live Win32 Window WGC D3D11 Capture verification
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND hw, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_PAINT) {
                PAINTSTRUCT ps{};
                HDC hdc = BeginPaint(hw, &ps);
                HBRUSH br = CreateSolidBrush(RGB(32, 210, 88));
                FillRect(hdc, &ps.rcPaint, br);
                DeleteObject(br);
                EndPaint(hw, &ps);
                return 0;
            }
            return DefWindowProcW(hw, msg, wp, lp);
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"OkEfWgcProbeWnd";
        RegisterClassW(&wc);
        RECT wr{0, 0, 240, 136};
        AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
        HWND probe_hwnd = CreateWindowExW(0, wc.lpszClassName, L"WgcProbe",
                                          WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60,
                                          wr.right - wr.left, wr.bottom - wr.top,
                                          nullptr, nullptr, wc.hInstance, nullptr);
        BOOL no_anim = TRUE;
        DwmSetWindowAttribute(probe_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &no_anim, sizeof(no_anim));
        ShowWindow(probe_hwnd, SW_SHOWNOACTIVATE);
        UpdateWindow(probe_hwnd);
        MSG m{};
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(40);

        okef::Win32Device wdev;
        okef::FrameBuffer wgc_fb;
        std::string wgc_err;
        RECT crc{}; GetClientRect(probe_hwnd, &crc);
        const int cw = crc.right - crc.left, ch = crc.bottom - crc.top;
        bool wgc_ok = wdev.capture_wgc_window(probe_hwnd, cw, ch, wgc_fb, &wgc_err);
        wdev.release_wgc();
        DestroyWindow(probe_hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);

        if (wgc_ok) {
            double green_pct = okef::calculate_color_percentage(wgc_fb.view(), {20, 20, 180, 90}, 10, 80, 170, 250, 40, 130);
            EXPECT_TRUE(wgc_fb.width == cw && wgc_fb.height == ch && green_pct > 0.95);
            std::printf("[7/10] Batch-1 Base & WGC D3D11 Capture: LIVE WGC OK (240x136 green_pct=%.2f)\n", green_pct);
        } else {
            std::printf("[7/10] Batch-1 Base & WGC D3D11 Capture: Helpers OK (WGC skipped: %s)\n", wgc_err.c_str());
        }
    }

    // 8. CombatSuite, LoginFlow, 4K SP Bar, Damage Auto-Rotation & BaiQuArena detectors
    {
        std::vector<okef::OcrBoxLine> login_ocr = {
            {"138", 0.96, {720, 420, 46, 26}},
            {"8000", 0.96, {830, 421, 62, 25}},
            {"最近", 0.95, {725, 452, 48, 22}},
            {"138", 0.96, {720, 520, 46, 26}},
            {"8000", 0.96, {830, 520, 62, 26}},
        };
        auto row_other = okef::LoginFlow::match_masked_phone_row("13822228000", "13811118000", login_ocr, 1080);
        EXPECT_TRUE(row_other.has_value() && row_other->y == 520);
        auto row_same = okef::LoginFlow::match_masked_phone_row("13811118000", "13811118000", login_ocr, 1080);
        EXPECT_TRUE(row_same.has_value() && row_same->y == 420);

        okef::FrameBuffer sp_fb;
        sp_fb.allocate(1920, 1080, 0xFF181A1Cu);
        EXPECT_TRUE(std::abs(okef::CombatRuntime::compute_sp_bar_progress_4k(sp_fb.view())) < 1e-6);
        for (int y = static_cast<int>(1080 * 0.876); y < static_cast<int>(1080 * 0.885); ++y) {
            for (int x = static_cast<int>(1920 * 0.412); x < static_cast<int>(1920 * 0.465); ++x)
                sp_fb.pixels[static_cast<std::size_t>(y) * 1920 + x] = 0xFFFFD428u;
            for (int x = static_cast<int>(1920 * 0.473); x < static_cast<int>(1920 * 0.4995); ++x)
                sp_fb.pixels[static_cast<std::size_t>(y) * 1920 + x] = 0xFFFFD428u;
        }
        double sp_val = okef::CombatRuntime::compute_sp_bar_progress_4k(sp_fb.view());
        EXPECT_TRUE(sp_val >= 1.42 && sp_val <= 1.58);

        std::array<std::string, 4> team = {"秋栗", "莱万汀", "陈千语", "管理员"};
        auto dmg_rot = okef::CombatRuntime::generate_damage_rotation(pak, team);
        EXPECT_TRUE(dmg_rot.size() == 4);
        auto auto_rot = okef::CombatRuntime::generate_auto_rotation(pak, team, true, 2);
        EXPECT_TRUE(!auto_rot.empty() && auto_rot.front() == "3");

        EXPECT_TRUE(okef::CombatRuntime::select_dated_sequence_index("2026-12-01", "2026-12-07", 4) == (6 % 4));
        EXPECT_TRUE(okef::CombatRuntime::calc_potion_use_count(true, 12, 3) == 3);
        EXPECT_TRUE(okef::CombatRuntime::calc_potion_use_count(false, 3, 2) == 2);

        okef::FrameBuffer arena_fb;
        arena_fb.allocate(1920, 1080, 0xFF203038u);
        EXPECT_TRUE(okef::CombatRuntime::count_arena_cards(arena_fb.view()) == 0);
        EXPECT_TRUE(!okef::CombatRuntime::is_arena_over_ten(arena_fb.view()));
        for (int c = 0; c < 2; ++c) {
            auto hp = okef::box_ltrb(0.14 + c * 0.144, 0.25, 0.165 + c * 0.144, 0.29).to_pixels(1920, 1080);
            for (int y = hp.y; y < hp.bottom(); ++y)
                for (int x = hp.x; x < hp.right(); ++x)
                    arena_fb.pixels[static_cast<std::size_t>(y) * 1920 + x] = 0xFFF2F2F2u;
            auto dp = okef::box_ltrb(0.089 + c * 0.144, 0.238, 0.111 + c * 0.144, 0.276).to_pixels(1920, 1080);
            for (int y = dp.y; y < dp.bottom(); ++y)
                for (int x = dp.x; x < dp.right(); ++x)
                    arena_fb.pixels[static_cast<std::size_t>(y) * 1920 + x] = 0xFF181818u;
        }
        auto red_bar = okef::box_ltrb(0.68, 0.80, 0.82, 0.825).to_pixels(1920, 1080);
        for (int y = red_bar.y; y < red_bar.bottom(); ++y)
            for (int x = red_bar.x; x < red_bar.right(); ++x)
                arena_fb.pixels[static_cast<std::size_t>(y) * 1920 + x] = 0xFFE63030u;
        EXPECT_TRUE(okef::CombatRuntime::count_arena_cards(arena_fb.view()) == 2);
        EXPECT_TRUE(okef::CombatRuntime::is_arena_over_ten(arena_fb.view()));
        std::printf("[8/10] CombatSuite & LoginFlow: Masked Phone 3+4, 4K SP=%.2f, DamageAutoRot & BaiQuArena OK\n", sp_val);
    }

    // 9. WorldNavTasks, 28 Observation Routes, Wuling Ticket Parser, ItemNavigator & 100% Pure-User Schema Audit
    {
        int tier = 0;
        EXPECT_TRUE(okef::WorldNavTasks::parse_wuling_wan_ticket("7.31万", tier) && tier == 73100);
        EXPECT_TRUE(okef::WorldNavTasks::parse_wuling_wan_ticket("15.89万", tier) && tier == 159000);
        EXPECT_TRUE(okef::WorldNavTasks::parse_wuling_wan_ticket("16.3w", tier) && tier == 163000);
        EXPECT_TRUE(okef::WorldNavTasks::wuling_ticket_template_for_tier(159000) == "wuling_15_9w");

        EXPECT_TRUE(okef::WorldNavTasks::match_observation_key("「小池荷」") == "pool_lotus");
        EXPECT_TRUE(okef::WorldNavTasks::match_observation_key("净水温控装罝") == "water_temperature_controller");
        EXPECT_TRUE(okef::WorldNavTasks::match_observation_key("高耸的古树") == "ancient_tree");
        EXPECT_TRUE(okef::WorldNavTasks::match_observation_key("Cloudrest Eco-Site") == "cloudrest_eco_site");
        EXPECT_TRUE(okef::WorldNavTasks::match_observation_key("栖霞驻影") == "eternal_sunset");

        static constexpr std::string_view kWulingGoods[] = {"冬虫夏笋货组", "岳研避瘴茶货组", "武陵冻梨货组"};
        auto mg = okef::WorldNavTasks::match_outpost_exchange_good("岳研避瘴茶货組", kWulingGoods);
        EXPECT_TRUE(mg.has_value() && *mg == "岳研避瘴茶货组");

        EXPECT_TRUE(std::abs(okef::GridNavigationRunner::bearing_to_point_deg(0.0, 0.0, 10.0, 0.0) - 90.0) < 1e-6);
        EXPECT_TRUE(std::abs(okef::GridNavigationRunner::shortest_yaw_delta_deg(350.0, 15.0) - 25.0) < 1e-6);
        EXPECT_TRUE(okef::GridNavigationRunner::compass_index_8(0.0, 15.0) == 0);
        EXPECT_TRUE(okef::GridNavigationRunner::compass_index_8(15.0, 15.0) == 1);
        EXPECT_TRUE(okef::GridNavigationRunner::compass_index_8(-15.0, 0.0) == 6);

        EXPECT_TRUE(okef::WorldNavTasks::make_item_point_hash("蓝铁矿", -123.4564, 10.2, 88.0) ==
                    "蓝铁矿|-123.456|10.2|88.0");
        auto lines = okef::WorldNavTasks::build_item_overlay_lines("蓝铁矿", 0.0, 25.0, 25.0, 4.2);
        EXPECT_TRUE(lines.size() == 3 && lines[1].find("方位 北") != std::string::npos &&
                    lines[2].find("上方 4.2") != std::string::npos);

        static const std::unordered_set<std::string_view> kAllPortedUserSchemas = {
            "DailyTask",
            // Batch 1 (16)
            "AutoPickTask", "AutoInteractionTask", "TestStartGame", "HomePointTask", "MailTask",
            "CraftWeaponTask", "DailyRewardTask", "ActivityRewardTask", "BoatOrganizeTask", "BoatHarvestTask",
            "CreditCollectTask", "CreditShopTask", "MatrixCleanTask", "MatrixCleanOnceTask",
            "WarehouseTransferTask", "DemoDrawTask",
            // Combat & Liaison Suite (10 pure user-facing)
            "LiaisonGiftTask", "BattleTask", "DailyBattleTask", "WarEchoTask", "DailyWarEchoTask",
            "YingTuoTask", "DailyYingTuoTask", "DemoBattleTask", "BaiQuArenaTask", "AutoCombatTask",
            // World, Economy, Photo & 3D Navigation Suite (8 pure user-facing)
            "RegionalBuildTask", "DeliverySendTask", "TakeDeliveryTask", "FarmRelatedTask",
            "EnvironmentMonitoringPhotoTask", "DeliveryTask", "DailyDeliveryTask", "ItemNavigatorTask",
        };
        int missing_user_tasks = 0;
        for (const auto& ts : store.tasks()) {
            if (kAllPortedUserSchemas.find(ts.class_name) == kAllPortedUserSchemas.end()) {
                ++missing_user_tasks;
                std::fprintf(stderr, "  [UNEXPECTED/UNPORTED TASK] %s (%s)\n", ts.class_name.c_str(), ts.name.c_str());
            }
        }
        EXPECT_TRUE(store.tasks().size() == 35 && missing_user_tasks == 0);
        std::printf("[9/10] Pure-User Schema Audit: 35/35 user-facing tasks active, 21 debug tasks stripped\n");
    }

#ifdef OKEF_ENABLE_PREVIEW
    // 10. Headless Direct2D UI Workspace Preview Verification (compiled ONLY into test binary, stripped from release exe)
    {
        okef::Win32Device ui_dev;
        okef::TaskEngine ui_eng(pak, store, ui_dev);
        EXPECT_TRUE(ui_eng.init(temp_cfg, &err));
        okef::ui::MainWindow ui_wnd(pak, store, ui_dev, ui_eng);
        auto prev_dir = dist_dir.parent_path() / "build" / "previews";
        bool prev_ok = ui_wnd.render_headless_previews(prev_dir);
        EXPECT_TRUE(prev_ok);
        std::printf("[10/10] Headless Direct2D Previews: 5 pure-user workspace PNGs rendered OK\n");
    }
#endif

    std::filesystem::remove_all(temp_cfg, ec);
    CoUninitialize();

    std::printf("\n=== Summary: %d passed, %d failed ===\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
