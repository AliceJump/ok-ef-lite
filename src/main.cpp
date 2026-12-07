#include "core/config_store.h"
#include "core/pak_archive.h"
#include "platform/win32_device.h"
#include "runtime/task_engine.h"
#include "ui/main_window.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <malloc.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

std::filesystem::path executable_dir() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
}

void attach_parent_console_if_cli() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
        SetConsoleOutputCP(CP_UTF8);
    }
}

int run_self_test(const std::filesystem::path& app_dir, okef::PakArchive& pak,
                  okef::AppConfigStore& store, okef::TaskEngine& engine) {
    attach_parent_console_if_cli();
    std::string err;
    if (!pak.verify_all(&err)) {
        std::fprintf(stderr, "[FAIL] okef.pak CRC32 verify failed: %s\n", err.c_str());
        return 2;
    }
    if (store.tasks().size() < 50) {
        std::fprintf(stderr, "[FAIL] Expected >= 50 tasks in manifest, got %zu\n", store.tasks().size());
        return 3;
    }
    if (engine.templates().names().size() < 250) {
        std::fprintf(stderr, "[FAIL] Expected >= 250 cropped templates, got %zu\n", engine.templates().names().size());
        return 4;
    }

    okef::FrameBuffer dummy;
    dummy.allocate(640, 360, 0xFF222220u);
    auto yolo_res = engine.yolo().detect(dummy.view(), 0.45f, 0.45f, &err);
    if (!err.empty()) {
        std::fprintf(stderr, "[FAIL] YOLOv8 battle_end.oknn failed: %s\n", err.c_str());
        return 5;
    }
    // Unload YOLO weights before loading OCR so only active sub-task models reside in memory
    engine.yolo().unload();

    auto ocr_res = engine.ocr().recognize_single_line(dummy.view().subview({20, 20, 240, 48}), &err);
    if (!err.empty()) {
        std::fprintf(stderr, "[FAIL] PP-OCR rec.oknn failed: %s\n", err.c_str());
        return 6;
    }
    engine.ocr().unload();

    auto maps = engine.nav().available_maps();
    if (maps.empty()) {
        std::fprintf(stderr, "[FAIL] No navigation grids loaded\n");
        return 7;
    }
    auto nav_plan = engine.nav().plan_path(maps.front(), 0.0, 0.0, 30.0, 30.0, store.get_global_config("Nav Config"));

    std::printf("[PASS] OK-EF Lite Self-Test Passed!\n");
    std::printf("  App Dir       : %s\n", okef::wide_to_utf8(app_dir.wstring()).c_str());
    std::printf("  okef.pak      : %zu bytes (%u entries, 100%% CRC32 OK)\n", pak.file_size(), pak.entry_count());
    std::printf("  Tasks         : %zu tasks, %zu global configs\n", store.tasks().size(), store.global_configs().size());
    std::printf("  Templates     : %zu pre-cropped COCO templates\n", engine.templates().names().size());
    std::printf("  Nav Grids     : %zu maps (sample A* expanded=%d)\n", maps.size(), nav_plan.expanded_nodes);
    std::printf("  Neural Engine : YOLOv8 Q4 + PP-OCR Q8 AVX2 OK (detections=%zu, ocr_len=%zu)\n",
                yolo_res.size(), ocr_res.text.size());
    std::fflush(stdout);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool flag_self_test = false;
    bool flag_exit_after = false;
    std::string cli_task;
    std::filesystem::path preview_dir;

    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--self-test") {
            flag_self_test = true;
        } else if (arg == L"-e" || arg == L"--exit") {
            flag_exit_after = true;
        } else if ((arg == L"-t" || arg == L"--task") && i + 1 < argc) {
            cli_task = okef::wide_to_utf8(argv[++i]);
        } else if (arg == L"--render-preview" && i + 1 < argc) {
            preview_dir = argv[++i];
        }
    }
    if (argv)
        LocalFree(argv);

    const bool headless_mode = flag_self_test || !preview_dir.empty();
    HANDLE single_mutex = nullptr;
    if (!headless_mode && cli_task.empty()) {
        single_mutex = CreateMutexW(nullptr, TRUE, L"Local\\AliceJump_OkEfLite_SingleInstance");
        if (single_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND existing = FindWindowW(L"OkEfEndfieldTacticalMainWnd", nullptr)) {
                ShowWindow(existing, SW_RESTORE);
                SetForegroundWindow(existing);
            }
            CloseHandle(single_mutex);
            CoUninitialize();
            return 0;
        }
    }

    const std::filesystem::path app_dir = executable_dir();
    std::filesystem::path pak_path = app_dir / "okef.pak";
    if (!std::filesystem::is_regular_file(pak_path))
        pak_path = app_dir.parent_path() / "dist" / "okef.pak";

    okef::PakArchive pak;
    std::string err;
    if (!pak.open(pak_path.wstring(), &err)) {
        if (headless_mode) {
            attach_parent_console_if_cli();
            std::fprintf(stderr, "Failed to open okef.pak: %s\n", err.c_str());
        } else {
            MessageBoxW(nullptr, okef::utf8_to_wide("无法加载资产包 okef.pak: " + err).c_str(),
                        L"OK-EF Lite 启动错误", MB_ICONERROR | MB_OK);
        }
        if (single_mutex) CloseHandle(single_mutex);
        CoUninitialize();
        return 1;
    }

    okef::AppConfigStore store;
    if (!store.init(pak, app_dir / "configs", &err)) {
        if (headless_mode) {
            attach_parent_console_if_cli();
            std::fprintf(stderr, "Config init failed: %s\n", err.c_str());
        }
        if (single_mutex) CloseHandle(single_mutex);
        CoUninitialize();
        return 1;
    }

    okef::Win32Device device;
    okef::TaskEngine engine(pak, store, device);
    if (!engine.init(app_dir, &err)) {
        if (headless_mode) {
            attach_parent_console_if_cli();
            std::fprintf(stderr, "Engine init failed: %s\n", err.c_str());
        }
        if (single_mutex) CloseHandle(single_mutex);
        CoUninitialize();
        return 1;
    }
    pak.evict_all_except("fonts/Saira.ttf");

    if (flag_self_test) {
        int rc = run_self_test(app_dir, pak, store, engine);
        CoUninitialize();
        return rc;
    }

    if (!preview_dir.empty()) {
        attach_parent_console_if_cli();
        okef::ui::MainWindow wnd(pak, store, device, engine);
        bool ok = wnd.render_headless_previews(preview_dir);
        std::printf(ok ? "[PASS] Rendered 5 Endfield Tactical UI previews to %s\n"
                       : "[FAIL] Failed to render previews\n",
                    okef::wide_to_utf8(preview_dir.wstring()).c_str());
        std::fflush(stdout);
        CoUninitialize();
        return ok ? 0 : 1;
    }

    if (!cli_task.empty() && flag_exit_after) {
        attach_parent_console_if_cli();
        engine.start_task(cli_task);
        while (engine.status() != okef::RunStatus::Idle) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        CoUninitialize();
        return 0;
    }

    okef::ui::MainWindow main_wnd(pak, store, device, engine);
    if (!main_wnd.create_and_show(hInstance, nCmdShow)) {
        if (single_mutex) CloseHandle(single_mutex);
        CoUninitialize();
        return 1;
    }
    pak.evict_all_except("fonts/Saira.ttf");

    if (!cli_task.empty()) {
        engine.start_task(cli_task);
    }

    int exit_code = main_wnd.run_message_loop();
    engine.stop();
    if (single_mutex)
        CloseHandle(single_mutex);
    CoUninitialize();
    return exit_code;
}
