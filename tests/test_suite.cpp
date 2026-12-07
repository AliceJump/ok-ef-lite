#include "../src/core/config_store.h"
#include "../src/core/json_val.h"
#include "../src/core/pak_archive.h"
#include "../src/core/rotation_ast.h"
#include "../src/infer/ai_perception.h"
#include "../src/runtime/task_engine.h"
#include "../src/vision/vision_avx2.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>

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

    std::printf("=== OK-EF Lite Native C++20 Test & Benchmark Suite ===\n");

    // 1. PakArchive mmap & CRC32 test
    okef::PakArchive pak;
    std::string err;
    auto t0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(pak.open((dist_dir / "okef.pak").wstring(), &err));
    auto open_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_TRUE(pak.entry_count() >= 340);
    EXPECT_TRUE(pak.verify_all(&err));
    EXPECT_TRUE(pak.find("fonts/Saira.ttf").valid());
    EXPECT_TRUE(pak.find("icons/icon.png").valid());
    EXPECT_TRUE(pak.find("manifest.json").valid());
    std::printf("[1/6] PakArchive mmap open: %lld us (%u entries, %zu KB, CRC32 100%% OK)\n",
                static_cast<long long>(open_us), pak.entry_count(), pak.file_size() / 1024);

    // 2. AppConfigStore, Multi-Account overrides, Adaptive NavProfile & ParamPreviewModel
    okef::AppConfigStore store;
    EXPECT_TRUE(store.init(pak, temp_cfg, &err));
    EXPECT_TRUE(store.tasks().size() >= 55);
    EXPECT_TRUE(store.global_configs().size() >= 6);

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
    std::printf("[2/6] AppConfigStore: %zu tasks, %zu global configs, multi-account & ParamPreview OK\n",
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

    // Test _SKILL_EPS = 0.005 jitter tolerance (1.497 satisfies skill>=1.5!)
    okef::FixedCondProbe probe{{true, true, false, false}, true, 1.497};
    auto acts = okef::RotationAst::eval_actions(clean_ast, probe);
    EXPECT_TRUE(acts.size() == 4 && acts[0] == "1" && acts[1] == "e" && acts[2] == "ult_1" && acts[3] == "2");
    std::printf("[3/6] RotationAst: AST normalization, enabled=false skip, & 0.005 skill tolerance OK\n");

    // 4. Vision AVX2 ZNCC + 2-Stage Rotated Arrow Heading Test
    okef::TemplateBank tpl_bank;
    EXPECT_TRUE(tpl_bank.init(pak));
    EXPECT_TRUE(tpl_bank.names().size() == 297);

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
    EXPECT_TRUE(arrow && !arrow->empty());
    auto heading = okef::detect_arrow_heading(arrow->view(), arrow->view(), 0.60);
    EXPECT_TRUE(heading.valid && (heading.angle_deg <= 2.0 || heading.angle_deg >= 358.0));
    std::printf("[4/6] Vision AVX2: 297 templates, ZNCC exact hit in %lld us (score=%.4f), arrow angle=%.1f deg\n",
                static_cast<long long>(zncc_us), mhit.score, heading.angle_deg);

    // 5. GridNavPlanner A* + Zipline shortcut test
    okef::GridNavPlanner nav;
    EXPECT_TRUE(nav.init(pak));
    EXPECT_TRUE(nav.available_maps().size() >= 8);
    auto plan = nav.plan_path("map01_4", 181.0, 5.0, 1162.0, 253.0, store.get_global_config("Nav Config"));
    EXPECT_TRUE(plan.ok && plan.waypoints.size() >= 2);
    std::printf("[5/6] GridNavPlanner: %zu maps unpacked, A* expanded=%d, waypoints=%zu\n",
                nav.available_maps().size(), plan.expanded_nodes, plan.waypoints.size());

    // 6. Zero-DLL Neural Engine: YOLOv8 battle_end.oknn & PP-OCR det.oknn + rec.oknn
    okef::YoloDetector yolo;
    yolo.configure(dist_dir / "models");
    auto ty0 = std::chrono::steady_clock::now();
    EXPECT_TRUE(yolo.ensure_loaded(&err));
    auto yolo_hits = yolo.detect(canvas.view(), 0.45f, 0.45f, &err);
    auto yolo_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ty0).count();
    EXPECT_TRUE(err.empty());
    (void)yolo_hits;

    // Render crisp text onto a GDI bitmap ("终末地123") and verify real PP-OCR recognition!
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

    std::printf("[6/6] OknnEngine AVX2 Q8: YOLOv8 640x640=%lld ms | PP-OCR det+rec=%lld ms (read=\"%s\", conf=%.3f)\n",
                static_cast<long long>(yolo_ms), static_cast<long long>(ocr_ms),
                recognized.c_str(), ocr_lines.empty() ? 0.0 : ocr_lines.front().confidence);

    std::filesystem::remove_all(temp_cfg, ec);
    CoUninitialize();

    std::printf("\n=== Summary: %d passed, %d failed ===\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
