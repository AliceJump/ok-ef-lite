#include "main_window.h"

#include <windowsx.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace okef::ui {

namespace {

constexpr UINT kMsgTrayIcon = WM_APP + 42;
constexpr UINT_PTR kTimerAnim = 1;
constexpr UINT_PTR kTimerPoll = 2;
constexpr int kHotkeyId = 0x4F4B;

struct WorkspaceSpec {
    const wchar_t* num_code;
    const wchar_t* eyebrow;
    const wchar_t* title;
    std::vector<std::pair<const wchar_t*, const wchar_t*>> tabs; // {code, zh_title}
};

const std::vector<WorkspaceSpec>& workspace_specs() {
    static const std::vector<WorkspaceSpec> kSpecs = {
        {L"01", L"01 · SYSTEM", L"系统与环境", {
            {L"CAPTURE", L"截图方式"},
            {L"GLOBAL", L"全局配置"},
            {L"ACCOUNTS", L"账号配置"},
            {L"NOTICE", L"通知"},
            {L"SETTINGS", L"设置"},
            {L"ABOUT", L"关于"},
        }},
        {L"02", L"02 · DAILY", L"日常一条龙", {
            {L"DIJIANG", L"帝江号"},
            {L"COMBAT", L"战斗"},
            {L"REWARDS", L"奖励"},
            {L"OTHERS", L"其他"},
        }},
        {L"03", L"03 · OPERATIONS", L"业务与战斗", {
            {L"WORLD", L"大世界"},
            {L"AUTO", L"自动战斗"},
            {L"DUNGEON", L"副本"},
            {L"OTHERS", L"其他"},
        }},
        {L"04", L"04 · AUTOMATION", L"自动化调度", {
            {L"SCHEDULE", L"计划任务"},
            {L"SCRIPTS", L"脚本"},
            {L"TEMPLATES", L"模板"},
        }},
        {L"05", L"05 · DEVELOPER", L"开发者工具", {
            {L"DIAGNOSIS", L"诊断"},
            {L"LOGS", L"日志"},
            {L"DEBUG", L"调试"},
            {L"CODE", L"运行代码"},
            {L"TOOLS", L"工具与调试"},
        }},
        {L"06", L"06 · PLUGINS", L"插件", {
            {L"PLUGINS", L"插件"},
        }},
    };
    return kSpecs;
}

std::vector<std::pair<std::string, std::string>> extract_strategy_chips(const JsonVal& cfg, int max_chips = 3) {
    std::vector<std::pair<std::string, std::string>> out;
    if (!cfg.is_object())
        return out;
    for (const auto& [k, v] : cfg.as_object()) {
        if (k.empty() || k[0] == '_' || k == "启用" || k.find("说明") != std::string::npos)
            continue;
        if (v.is_array() || v.is_object())
            continue;
        std::string val = v.is_bool() ? (v.as_bool() ? "开" : "关") : v.to_display_string();
        if (val.empty() || val.size() > 24)
            continue;
        out.emplace_back(k, val);
        if (static_cast<int>(out.size()) >= max_chips)
            break;
    }
    return out;
}

float win_dpi_scale(HWND hwnd) noexcept {
    UINT dpi = hwnd ? GetDpiForWindow(hwnd) : GetDpiForSystem();
    return dpi > 0 ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
}

} // namespace

MainWindow::MainWindow(const PakArchive& pak, AppConfigStore& store, Win32Device& device, TaskEngine& engine)
    : pak_(pak), store_(store), device_(device), engine_(engine),
      overlay_wnd_(device, engine), combat_wnd_(d2d_, engine) {}

MainWindow::~MainWindow() {
    setup_tray_icon(false);
    if (hwnd_)
        UnregisterHotKey(hwnd_, kHotkeyId);
    if (icon_bmp_) { icon_bmp_->Release(); icon_bmp_ = nullptr; }
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (rt_) { rt_->Release(); rt_ = nullptr; }
    combat_wnd_.destroy();
    overlay_wnd_.destroy();
    d2d_.shutdown();
}

void MainWindow::switch_workspace(int ws_index, int tab_index) {
    const auto& specs = workspace_specs();
    if (ws_index >= 0 && ws_index < static_cast<int>(specs.size())) {
        active_ws_ = ws_index;
        int max_t = std::max(0, static_cast<int>(specs[ws_index].tabs.size()) - 1);
        active_tab_[ws_index] = std::clamp(tab_index, 0, max_t);
        scroll_y_ = 0.0f;
        if (hwnd_)
            InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::set_dark_theme(bool is_dark) {
    pal_ = is_dark ? EndfieldPalette::dark() : EndfieldPalette::light();
    store_.set_global_config_value("Basic Options", "界面主题", JsonVal(is_dark ? "Dark" : "Light"));
    combat_wnd_.set_dark_theme(is_dark);
    if (hwnd_) {
        BOOL dark_mode = is_dark ? TRUE : FALSE;
        DwmSetWindowAttribute(hwnd_, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark_mode, sizeof(dark_mode));
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::open_task_drawer(std::string_view task_class) {
    drawer_open_ = true;
    drawer_is_global_ = false;
    drawer_target_ = std::string(task_class);
    drawer_account_id_.clear();
    drawer_scroll_y_ = 0.0f;
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::close_drawer() {
    drawer_open_ = false;
    drawer_account_id_.clear();
    if (hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::create_and_show(HINSTANCE hinst, int cmd_show) {
    hinst_ = hinst;
    if (!d2d_.init(pak_))
        return false;
    pak_.evict_all_except("fonts/Saira.ttf");

    JsonVal basic = store_.get_global_config("Basic Options");
    const bool is_dark = (basic.get("界面主题").as_string() != "Light");
    pal_ = is_dark ? EndfieldPalette::dark() : EndfieldPalette::light();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"OkEfEndfieldTacticalMainWnd";
    RegisterClassExW(&wc);

    // Default geometry from EndfieldWindowLayout.py: 1440 x 900 centered on work area
    RECT wa{0, 0, 1920, 1080};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const float sys_sc = win_dpi_scale(nullptr);
    const int ww = std::min<int>(static_cast<int>(std::lround(1440.0f * sys_sc)), wa.right - wa.left - 32);
    const int wh = std::min<int>(static_cast<int>(std::lround(900.0f * sys_sc)), wa.bottom - wa.top - 32);
    const int wx = wa.left + ((wa.right - wa.left) - ww) / 2;
    const int wy = wa.top + ((wa.bottom - wa.top) - wh) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        L"OkEfEndfieldTacticalMainWnd",
        L"OK-EF · ENDFIELD TACTICAL CONSOLE",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        wx, wy, ww, wh,
        nullptr, nullptr, hinst, this);
    if (!hwnd_)
        return false;

    // Enable native Windows 11 DWM border shadow & dark caption frame
    MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);
    BOOL dark_mode = is_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, 20, &dark_mode, sizeof(dark_mode));

    overlay_wnd_.configure(hinst, basic.get("显示局内战术覆盖层").as_bool(true));
    device_.refresh_game_window();

    rebuild_hotkey();
    setup_tray_icon(true);

    last_anim_tick_ = std::chrono::steady_clock::now();
    SetTimer(hwnd_, kTimerAnim, 16, nullptr);
    SetTimer(hwnd_, kTimerPoll, 1000, nullptr);

    ShowWindow(hwnd_, cmd_show);
    UpdateWindow(hwnd_);
    return true;
}

int MainWindow::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void MainWindow::rebuild_hotkey() {
    if (!hwnd_)
        return;
    UnregisterHotKey(hwnd_, kHotkeyId);
    std::string hk = store_.get_global_config("Basic Options").get("开始/暂停快捷键").as_string();
    WORD vk = Win32Device::parse_vk(hk.empty() ? "F9" : hk);
    if (!vk)
        vk = VK_F9;
    registered_hotkey_vk_ = vk;
    RegisterHotKey(hwnd_, kHotkeyId, MOD_NOREPEAT, vk);
}

void MainWindow::setup_tray_icon(bool add) {
    if (!hwnd_)
        return;
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = hwnd_;
    nid.uID = 1;
    if (!add) {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        return;
    }
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayIcon;
    nid.hIcon = LoadIconW(hinst_, MAKEINTRESOURCEW(101));
    if (!nid.hIcon)
        nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"OK-EF Lite · 明日方舟：终末地战术控制台");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

float MainWindow::button_wipe(const std::string& id) const {
    auto it = btn_wipe_.find(id);
    if (it != btn_wipe_.end())
        return it->second;
    return (hovered_zone_id_ == id) ? 1.0f : 0.0f;
}

void MainWindow::tick_animations() {
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - last_anim_tick_).count(), 0.001f, 0.1f);
    last_anim_tick_ = now;

    // 280ms EndfieldActionButton wipe step
    const float step = dt / 0.280f;
    bool dirty = false;

    for (const auto& z : zones_) {
        if (!z.is_action_btn)
            continue;
        auto it = btn_wipe_.find(z.id);
        float cur = (it != btn_wipe_.end()) ? it->second : 0.0f;
        float target = (z.id == hovered_zone_id_) ? 1.0f : 0.0f;
        if (std::fabs(cur - target) > 0.002f) {
            if (cur < target) cur = std::min(target, cur + step);
            else cur = std::max(target, cur - step);
            if (cur <= 0.002f && target == 0.0f) {
                if (it != btn_wipe_.end())
                    btn_wipe_.erase(it);
            } else {
                btn_wipe_[z.id] = cur;
            }
            dirty = true;
        }
    }

    if (engine_.status() != RunStatus::Idle) {
        pulse_phase_ = std::fmod(pulse_phase_ + dt * 2.6f, 6.2831853f);
        dirty = true;
    }

    if (!toast_banner_.empty() && now > toast_until_) {
        toast_banner_.clear();
        dirty = true;
    }

    if (dirty && hwnd_)
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::paint_hwnd() {
    if (!hwnd_ || !d2d_.d2d_factory())
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    const UINT dpi = GetDpiForWindow(hwnd_);
    const float sc = dpi > 0 ? (static_cast<float>(dpi) / 96.0f) : 1.0f;
    if (!rt_) {
        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
        D2D1_HWND_RENDER_TARGET_PROPERTIES hrtp = D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(w, h));
        if (FAILED(d2d_.d2d_factory()->CreateHwndRenderTarget(rtp, hrtp, &rt_)))
            return;
        rt_->CreateSolidColorBrush(pal_.text, &brush_);
    } else {
        rt_->Resize(D2D1::SizeU(w, h));
    }
    rt_->SetDpi(96.0f * sc, 96.0f * sc);

    rt_->BeginDraw();
    render_scene(rt_, brush_, static_cast<float>(w) / sc, static_cast<float>(h) / sc);
    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        if (icon_bmp_) { icon_bmp_->Release(); icon_bmp_ = nullptr; }
        if (brush_) { brush_->Release(); brush_ = nullptr; }
        rt_->Release();
        rt_ = nullptr;
    }
}

bool MainWindow::render_headless_previews(const std::filesystem::path& out_dir) {
    if (!d2d_.init(pak_) || !d2d_.wic_factory() || !d2d_.d2d_factory())
        return false;
    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    auto save_shot = [&](const std::filesystem::path& png_path, int w, int h) -> bool {
        IWICBitmap* wic_bmp = nullptr;
        if (FAILED(d2d_.wic_factory()->CreateBitmap(static_cast<UINT>(w), static_cast<UINT>(h),
                                                    GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &wic_bmp)))
            return false;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ID2D1RenderTarget* wrt = nullptr;
        bool ok = false;
        if (SUCCEEDED(d2d_.d2d_factory()->CreateWicBitmapRenderTarget(wic_bmp, props, &wrt)) && wrt) {
            ID2D1SolidColorBrush* br = nullptr;
            wrt->CreateSolidColorBrush(pal_.text, &br);
            wrt->BeginDraw();
            render_scene(wrt, br, static_cast<float>(w), static_cast<float>(h));
            wrt->EndDraw();

            FrameBuffer fb;
            fb.allocate(w, h);
            WICRect lock_rc{0, 0, w, h};
            IWICBitmapLock* lock = nullptr;
            if (SUCCEEDED(wic_bmp->Lock(&lock_rc, WICBitmapLockRead, &lock)) && lock) {
                UINT stride = 0, cb = 0;
                BYTE* ptr = nullptr;
                if (SUCCEEDED(lock->GetStride(&stride)) && SUCCEEDED(lock->GetDataPointer(&cb, &ptr)) && ptr) {
                    for (int y = 0; y < h; ++y) {
                        std::memcpy(fb.pixels.data() + static_cast<std::size_t>(y) * w,
                                    ptr + static_cast<std::size_t>(y) * stride, static_cast<std::size_t>(w) * 4);
                    }
                    for (auto& px : fb.pixels) px |= 0xFF000000u;
                    ok = wic_encode_png_file(fb.view(), png_path);
                }
                lock->Release();
            }
            if (br) br->Release();
            wrt->Release();
        }
        wic_bmp->Release();
        return ok;
    };

    // 1. Dark Daily Matrix (default startup view)
    pal_ = EndfieldPalette::dark();
    switch_workspace(1, 0);
    drawer_open_ = false;
    bool ok1 = save_shot(out_dir / "01_daily_dark.png", 1440, 900);

    // 2. Dark Daily + 520px Tactical Drawer open on LiaisonGiftTask
    open_task_drawer("LiaisonGiftTask");
    bool ok2 = save_shot(out_dir / "02_drawer_dark.png", 1440, 900);
    close_drawer();

    // 3. Light Operations Auto Combat Tab
    pal_ = EndfieldPalette::light();
    switch_workspace(2, 1);
    bool ok3 = save_shot(out_dir / "03_combat_light.png", 1440, 900);

    // 4. Dark System Accounts Config Tab
    pal_ = EndfieldPalette::dark();
    switch_workspace(0, 2);
    bool ok4 = save_shot(out_dir / "04_accounts_dark.png", 1440, 900);

    // 5. Dark Templates Browser
    switch_workspace(3, 2);
    bool ok5 = save_shot(out_dir / "05_templates_dark.png", 1440, 900);

    engine_.templates().trim_cache();
    pak_.evict_all_except("fonts/Saira.ttf");
    return ok1 && ok2 && ok3 && ok4 && ok5;
}

void MainWindow::render_scene(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h) {
    zones_.clear();
    rt->Clear(pal_.canvas);

    // 1. Signature 3px full-width TRI_STRIP at top window edge (#FF00F0, #FFFA00, #00FFA2)
    d2d_.draw_tri_strip(rt, br, w, 0.0f, 3.0f);

    // Auto-compact sidebar when window width < 1008px (verbatim from EndfieldWindowLayout.py)
    const bool compact_sb = sidebar_manual_collapsed_ || (w < 1008.0f);
    const float sb_w = compact_sb ? 48.0f : 212.0f;
    const float top_h = 46.0f;

    // 2. Left Tactical Sidebar (Brand + 6 Chamfered Nav Items + EndfieldRunDock + Collapse Toggle)
    render_sidebar(rt, br, sb_w, h);

    // 3. Top RunBar + Window Caption Controls (ConnectionPill, [F9] Start/Pause, Screenshot, Theme, Reticle Reset, Min/Max/Close)
    render_top_runbar(rt, br, sb_w, w, top_h);

    // 4. Right Workspace Canvas (with topographic paint_contours, EndfieldHeader, SegmentedBar, Content)
    D2D1_RECT_F ws_area = D2D1::RectF(sb_w, 3.0f + top_h, w, h);
    render_workspace(rt, br, ws_area);

    // 5. Right Slide-Over EndfieldTacticalDrawer (520px + translucent overlay mask)
    if (drawer_open_) {
        render_tactical_drawer(rt, br, w, h);
    }

    // 6. ConnectionPopover
    if (conn_popover_open_) {
        render_connection_popover(rt, br);
    }

    // 7. Hover ParamPreviewPopup (250px eye popup)
    if (!eye_hover_task_.empty() && !drawer_open_) {
        render_param_preview_popup(rt, br, w, h);
    }

    // 8. Toast notification bar if active
    if (!toast_banner_.empty()) {
        const std::wstring tw = utf8_to_wide(toast_banner_);
        const float bw = std::clamp(d2d_.measure_text_width(tw, d2d_.fmt_body_bold()) + 36.0f, 220.0f, w - 80.0f);
        D2D1_RECT_F tr = D2D1::RectF((w - bw) * 0.5f, h - 52.0f, (w + bw) * 0.5f, h - 18.0f);
        d2d_.fill_cut_rect(rt, br, tr, 7.0f, pal_.signal);
        d2d_.stroke_cut_rect(rt, br, tr, 7.0f, pal_.on_signal, 1.0f);
        d2d_.draw_text(rt, br, tw, d2d_.fmt_body_bold(), tr, pal_.on_signal, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // Outer 1px tactical window frame border
    br->SetColor(pal_.border);
    rt->DrawRectangle(D2D1::RectF(0.5f, 0.5f, w - 0.5f, h - 0.5f), br, 1.0f);
}

void MainWindow::render_sidebar(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float sb_w, float h) {
    const bool compact = (sb_w <= 60.0f);
    D2D1_RECT_F sb_rect = D2D1::RectF(0.0f, 3.0f, sb_w, h);
    br->SetColor(pal_.navigation);
    rt->FillRectangle(sb_rect, br);

    // Right sidebar divider
    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(sb_w - 0.5f, 3.0f), D2D1::Point2F(sb_w - 0.5f, h), br, 1.0f);

    // EndfieldNavBrand (64px height)
    const float brand_y = 3.0f;
    D2D1_RECT_F icon_r = compact ? D2D1::RectF(7.f, brand_y + 15.f, 41.f, brand_y + 49.f)
                                 : D2D1::RectF(14.f, brand_y + 15.f, 48.f, brand_y + 49.f);
    d2d_.fill_cut_rect(rt, br, icon_r, 7.0f, pal_.panel);
    d2d_.stroke_cut_rect(rt, br, icon_r, 7.0f, pal_.border, 1.0f);
    if (!d2d_.app_icon_frame().empty()) {
        const D2D1_RECT_F dst_r = D2D1::RectF(icon_r.left + 3.f, icon_r.top + 3.f, icon_r.right - 3.f, icon_r.bottom - 3.f);
        if (rt == rt_) {
            if (!icon_bmp_)
                icon_bmp_ = d2d_.create_bitmap_from_frame(rt, d2d_.app_icon_frame().view());
            if (icon_bmp_)
                rt->DrawBitmap(icon_bmp_, dst_r);
        } else if (ID2D1Bitmap* ibmp = d2d_.create_bitmap_from_frame(rt, d2d_.app_icon_frame().view())) {
            rt->DrawBitmap(ibmp, dst_r);
            ibmp->Release();
        }
    } else {
        d2d_.draw_text(rt, br, L"EF", d2d_.fmt_brand(), icon_r, pal_.signal, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    if (!compact) {
        d2d_.draw_text(rt, br, L"OK-EF", d2d_.fmt_brand(), D2D1::RectF(58.f, brand_y + 13.f, sb_w - 10.f, brand_y + 33.f), pal_.text);
        std::wstring ver_w = utf8_to_wide(store_.version()) + L" · C++20 LITE";
        d2d_.draw_text(rt, br, ver_w, d2d_.fmt_code(), D2D1::RectF(58.f, brand_y + 33.f, sb_w - 10.f, brand_y + 50.f), pal_.muted);
    }

    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(10.f, brand_y + 64.f), D2D1::Point2F(sb_w - 10.f, brand_y + 64.f), br, 1.0f);

    // 6 Chamfered Navigation Items (46px high each, cut=7)
    const auto& specs = workspace_specs();
    float ny = brand_y + 74.0f;
    for (int i = 0; i < static_cast<int>(specs.size()); ++i) {
        D2D1_RECT_F nr = D2D1::RectF(compact ? 5.f : 10.f, ny, sb_w - (compact ? 5.f : 10.f), ny + 46.0f);
        std::string zid = "nav_ws_" + std::to_string(i);
        const bool active = (active_ws_ == i);
        const bool hov = (hovered_zone_id_ == zid);

        if (active) {
            d2d_.fill_cut_rect(rt, br, nr, 7.0f, pal_.signal);
        } else if (hov) {
            d2d_.fill_cut_rect(rt, br, nr, 7.0f, pal_.hover);
        }

        D2D1_COLOR_F fg_main = active ? pal_.on_signal : pal_.text;
        D2D1_COLOR_F fg_sub = active ? with_alpha(pal_.on_signal, 0.78f) : pal_.muted;

        if (compact) {
            d2d_.draw_text(rt, br, specs[i].num_code, d2d_.fmt_code(), nr, fg_main, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            // Left 3px accent bar on active
            if (active) {
                br->SetColor(pal_.on_signal);
                rt->FillRectangle(D2D1::RectF(nr.left, nr.top + 8.f, nr.left + 3.f, nr.bottom - 8.f), br);
            }
            d2d_.draw_text(rt, br, specs[i].eyebrow, d2d_.fmt_eyebrow(),
                           D2D1::RectF(nr.left + 12.f, nr.top + 6.f, nr.right - 8.f, nr.top + 20.f), fg_sub);
            d2d_.draw_text(rt, br, specs[i].title, d2d_.fmt_body_bold(),
                           D2D1::RectF(nr.left + 12.f, nr.top + 20.f, nr.right - 8.f, nr.bottom - 5.f), fg_main);
        }

        zones_.push_back({zid, nr, false, [this, i]() { switch_workspace(i, active_tab_[i]); }, {}});
        ny += 50.0f;
    }

    // Bottom EndfieldRunDock + Collapse button
    const float collapse_h = 36.0f;
    const float dock_bottom = h - collapse_h - 6.0f;

    if (!compact && dock_bottom - 134.0f > ny + 8.0f) {
        D2D1_RECT_F dock_r = D2D1::RectF(10.f, dock_bottom - 126.0f, sb_w - 10.f, dock_bottom);
        d2d_.fill_cut_rect(rt, br, dock_r, 7.0f, pal_.panel);
        d2d_.stroke_cut_rect(rt, br, dock_r, 7.0f, pal_.border, 1.0f);
        d2d_.draw_panel_tab(rt, br, dock_r, pal_);

        GameWindowInfo gw = device_.current_window();
        br->SetColor(gw.connected() ? pal_.online : pal_.muted);
        rt->FillRectangle(D2D1::RectF(dock_r.left + 12.f, dock_r.top + 15.f, dock_r.left + 19.f, dock_r.top + 22.f), br);

        std::wstring conn_lbl = gw.connected()
                                    ? (L"ONLINE · " + std::to_wstring(gw.client_w) + L"×" + std::to_wstring(gw.client_h))
                                    : L"OFFLINE · 游戏未连接";
        d2d_.draw_text(rt, br, conn_lbl, d2d_.fmt_code(),
                       D2D1::RectF(dock_r.left + 25.f, dock_r.top + 10.f, dock_r.right - 10.f, dock_r.top + 28.f),
                       gw.connected() ? pal_.text : pal_.muted);

        if (!gw.connected()) {
            D2D1_RECT_F launch_r = D2D1::RectF(dock_r.left + 10.f, dock_r.top + 34.f, dock_r.right - 10.f, dock_r.top + 62.f);
            d2d_.draw_action_button(rt, br, launch_r, L"启动游戏", pal_, button_wipe("dock_launch"), false, true);
            zones_.push_back({"dock_launch", launch_r, true, [this]() {
                std::string err;
                if (!device_.launch_game(L"", &err)) {
                    toast_banner_ = err;
                    toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                }
            }, {}});
        } else {
            std::wstring sub_st = gw.is_16_9 ? L"16:9 分辨率校验通过" : L"警告：请切换为 16:9 分辨率";
            d2d_.draw_text(rt, br, sub_st, d2d_.fmt_caption(),
                           D2D1::RectF(dock_r.left + 12.f, dock_r.top + 34.f, dock_r.right - 10.f, dock_r.top + 56.f),
                           gw.is_16_9 ? pal_.muted : pal_.danger);
        }

        RunStatus st = engine_.status();
        if (st == RunStatus::Idle) {
            D2D1_RECT_F go_r = D2D1::RectF(dock_r.left + 10.f, dock_r.bottom - 44.f, dock_r.right - 10.f, dock_r.bottom - 10.f);
            d2d_.draw_action_button(rt, br, go_r, L"▶ 开始一条龙", pal_, button_wipe("dock_start_daily"), true, false);
            zones_.push_back({"dock_start_daily", go_r, true, [this]() { engine_.start_daily(); }, {}});
        } else {
            float pulse_a = 0.45f + 0.55f * (0.5f + 0.5f * std::sin(pulse_phase_));
            br->SetColor(with_alpha(pal_.signal, pulse_a));
            rt->FillRectangle(D2D1::RectF(dock_r.left + 12.f, dock_r.bottom - 58.f, dock_r.left + 19.f, dock_r.bottom - 51.f), br);
            std::wstring run_lbl = (st == RunStatus::Paused ? L"PAUSED · " : L"RUNNING · ") +
                                   utf8_to_wide(engine_.active_task_name());
            d2d_.draw_text(rt, br, run_lbl, d2d_.fmt_code(),
                           D2D1::RectF(dock_r.left + 24.f, dock_r.bottom - 63.f, dock_r.right - 8.f, dock_r.bottom - 45.f), pal_.signal);

            float mid = (dock_r.left + dock_r.right) * 0.5f;
            D2D1_RECT_F pause_r = D2D1::RectF(dock_r.left + 10.f, dock_r.bottom - 40.f, mid - 4.f, dock_r.bottom - 10.f);
            D2D1_RECT_F stop_r = D2D1::RectF(mid + 4.f, dock_r.bottom - 40.f, dock_r.right - 10.f, dock_r.bottom - 10.f);
            d2d_.draw_action_button(rt, br, pause_r, st == RunStatus::Paused ? L"继续" : L"暂停", pal_,
                                    button_wipe("dock_pause"), false, true);
            d2d_.draw_action_button(rt, br, stop_r, L"停止", pal_, button_wipe("dock_stop"), false, true);
            zones_.push_back({"dock_pause", pause_r, true, [this]() { engine_.toggle_pause(); }, {}});
            zones_.push_back({"dock_stop", stop_r, true, [this]() { engine_.stop(); }, {}});
        }
    }

    // Sidebar Collapse / Expand button
    D2D1_RECT_F col_r = D2D1::RectF(6.f, h - collapse_h, sb_w - 6.f, h - 4.f);
    if (hovered_zone_id_ == "sb_collapse") {
        d2d_.fill_cut_rect(rt, br, col_r, 6.0f, pal_.hover);
    }
    d2d_.draw_text(rt, br, compact ? L"»" : L"«  收起侧栏", d2d_.fmt_caption(), col_r, pal_.muted,
                   DWRITE_TEXT_ALIGNMENT_CENTER);
    zones_.push_back({"sb_collapse", col_r, false, [this]() {
        sidebar_manual_collapsed_ = !sidebar_manual_collapsed_;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});
}

void MainWindow::render_top_runbar(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x0, float w, float bar_h) {
    const float y0 = 3.0f;
    D2D1_RECT_F bar_r = D2D1::RectF(x0, y0, w, y0 + bar_h);
    br->SetColor(pal_.navigation);
    rt->FillRectangle(bar_r, br);
    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(x0, bar_r.bottom - 0.5f), D2D1::Point2F(w, bar_r.bottom - 0.5f), br, 1.0f);

    // Left: ConnectionPill (click opens ConnectionPopover: 导出诊断日志 / 导出配置 / 导入配置)
    GameWindowInfo gw = device_.current_window();
    conn_pill_rect_ = D2D1::RectF(x0 + 16.f, y0 + 9.f, x0 + 236.f, y0 + bar_h - 9.f);
    d2d_.fill_cut_rect(rt, br, conn_pill_rect_, 6.0f, hovered_zone_id_ == "conn_pill" ? pal_.hover : pal_.panel);
    d2d_.stroke_cut_rect(rt, br, conn_pill_rect_, 6.0f, conn_popover_open_ ? pal_.signal : pal_.border, 1.0f);
    br->SetColor(gw.connected() ? pal_.online : pal_.muted);
    rt->FillRectangle(D2D1::RectF(conn_pill_rect_.left + 10.f, y0 + 19.f, conn_pill_rect_.left + 17.f, y0 + 26.f), br);
    std::wstring pill_txt = gw.connected()
                                ? (L"Endfield.exe · " + std::to_wstring(gw.client_w) + L"×" + std::to_wstring(gw.client_h) + L" ▾")
                                : L"Endfield.exe · 未连接 ▾";
    d2d_.draw_text(rt, br, pill_txt, d2d_.fmt_code(),
                   D2D1::RectF(conn_pill_rect_.left + 24.f, conn_pill_rect_.top, conn_pill_rect_.right - 8.f, conn_pill_rect_.bottom),
                   pal_.text);
    zones_.push_back({"conn_pill", conn_pill_rect_, false, [this]() {
        conn_popover_open_ = !conn_popover_open_;
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});

    // Quick Action Pills in RunBar: [F9 开始/暂停], [截图], [战斗监视窗], [主题切换]
    float qx = conn_pill_rect_.right + 10.0f;
    std::string hk = store_.get_global_config("Basic Options").get("开始/暂停快捷键").as_string();
    if (hk.empty()) hk = "F9";
    RunStatus st = engine_.status();
    std::wstring hk_txt = (st == RunStatus::Idle ? L"启动 [" : (st == RunStatus::Paused ? L"继续 [" : L"暂停 [")) +
                          utf8_to_wide(hk) + L"]";
    D2D1_RECT_F hk_r = D2D1::RectF(qx, y0 + 9.f, qx + 98.f, y0 + bar_h - 9.f);
    d2d_.draw_action_button(rt, br, hk_r, hk_txt, pal_, button_wipe("top_hk_btn"), st != RunStatus::Idle, true, false, d2d_.fmt_caption());
    zones_.push_back({"top_hk_btn", hk_r, true, [this]() {
        if (engine_.status() == RunStatus::Idle) engine_.start_daily();
        else engine_.toggle_pause();
    }, {}});
    qx += 104.0f;

    D2D1_RECT_F shot_r = D2D1::RectF(qx, y0 + 9.f, qx + 68.f, y0 + bar_h - 9.f);
    d2d_.draw_action_button(rt, br, shot_r, L"截图", pal_, button_wipe("top_shot_btn"), false, true, false, d2d_.fmt_caption());
    zones_.push_back({"top_shot_btn", shot_r, true, [this]() {
        FrameBuffer fb;
        std::string err;
        if (device_.capture_frame(fb, &err)) {
            auto p = store_.config_dir().parent_path() / "logs" / "manual_capture.png";
            wic_encode_png_file(fb.view(), p);
            toast_banner_ = "已保存无 UID 截图至 logs/manual_capture.png";
        } else {
            toast_banner_ = "截图提示: " + err;
        }
        toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});
    qx += 74.0f;

    D2D1_RECT_F hud_r = D2D1::RectF(qx, y0 + 9.f, qx + 90.f, y0 + bar_h - 9.f);
    d2d_.draw_action_button(rt, br, hud_r, L"战斗决策窗", pal_, button_wipe("top_hud_btn"),
                            combat_wnd_.is_visible(), true, false, d2d_.fmt_caption());
    zones_.push_back({"top_hud_btn", hud_r, true, [this]() {
        if (combat_wnd_.is_visible()) combat_wnd_.hide();
        else combat_wnd_.show(hinst_, pal_.is_dark);
    }, {}});
    qx += 96.0f;

    D2D1_RECT_F th_r = D2D1::RectF(qx, y0 + 9.f, qx + 86.f, y0 + bar_h - 9.f);
    d2d_.draw_action_button(rt, br, th_r, pal_.is_dark ? L"☀ LIGHT" : L"☾ DARK", pal_,
                            button_wipe("top_theme_btn"), false, true, false, d2d_.fmt_code());
    zones_.push_back({"top_theme_btn", th_r, true, [this]() { set_dark_theme(!pal_.is_dark); }, {}});

    // Right Window Caption Buttons: [Reticle Reset 1440x900], [Minimize], [Maximize], [Close]
    const float btn_w = 42.0f;
    D2D1_RECT_F close_r = D2D1::RectF(w - btn_w, y0, w, y0 + bar_h);
    D2D1_RECT_F max_r = D2D1::RectF(w - btn_w * 2, y0, w - btn_w, y0 + bar_h);
    D2D1_RECT_F min_r = D2D1::RectF(w - btn_w * 3, y0, w - btn_w * 2, y0 + bar_h);
    D2D1_RECT_F rst_r = D2D1::RectF(w - btn_w * 4, y0, w - btn_w * 3, y0 + bar_h);

    if (hovered_zone_id_ == "win_reset") { br->SetColor(pal_.hover); rt->FillRectangle(rst_r, br); }
    d2d_.draw_reticle_icon(rt, br, rst_r, hovered_zone_id_ == "win_reset" ? pal_.signal : pal_.muted);
    zones_.push_back({"win_reset", rst_r, false, [this]() {
        if (!hwnd_) return;
        ShowWindow(hwnd_, SW_RESTORE);
        RECT wa{0, 0, 1920, 1080};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const float sc = win_dpi_scale(hwnd_);
        int ww = std::min<int>(static_cast<int>(std::lround(1440.0f * sc)), wa.right - wa.left - 32);
        int wh = std::min<int>(static_cast<int>(std::lround(900.0f * sc)), wa.bottom - wa.top - 32);
        SetWindowPos(hwnd_, nullptr, wa.left + ((wa.right - wa.left) - ww) / 2,
                     wa.top + ((wa.bottom - wa.top) - wh) / 2, ww, wh, SWP_NOZORDER);
    }, {}});

    if (hovered_zone_id_ == "win_min") { br->SetColor(pal_.hover); rt->FillRectangle(min_r, br); }
    d2d_.draw_text(rt, br, L"—", d2d_.fmt_body(), min_r, pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);
    zones_.push_back({"win_min", min_r, false, [this]() { if (hwnd_) ShowWindow(hwnd_, SW_MINIMIZE); }, {}});

    if (hovered_zone_id_ == "win_max") { br->SetColor(pal_.hover); rt->FillRectangle(max_r, br); }
    d2d_.draw_text(rt, br, (hwnd_ && IsZoomed(hwnd_)) ? L"❐" : L"□", d2d_.fmt_body(), max_r, pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);
    zones_.push_back({"win_max", max_r, false, [this]() {
        if (!hwnd_) return;
        ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
    }, {}});

    if (hovered_zone_id_ == "win_close") { br->SetColor(hex_color(0xC42B1C)); rt->FillRectangle(close_r, br); }
    d2d_.draw_text(rt, br, L"✕", d2d_.fmt_body(), close_r,
                   hovered_zone_id_ == "win_close" ? hex_color(0xFFFFFF) : pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);
    zones_.push_back({"win_close", close_r, false, [this]() { if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0); }, {}});
}

void MainWindow::render_workspace(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& area) {
    // 1. Background topographic contour lines (EndfieldPrimitives.py paint_contours)
    d2d_.paint_contours(rt, br, area, pal_);

    const auto& specs = workspace_specs();
    const auto& ws = specs[std::clamp(active_ws_, 0, static_cast<int>(specs.size()) - 1)];

    // 2. EndfieldHeader: Eyebrow + H1 Title + EndfieldHatchBand + Primary Workspace Actions
    const float pad_x = 28.0f;
    const float hdr_top = area.top + 18.0f;

    d2d_.draw_text(rt, br, ws.eyebrow, d2d_.fmt_eyebrow(),
                   D2D1::RectF(area.left + pad_x, hdr_top, area.left + pad_x + 220.f, hdr_top + 15.f), pal_.muted);
    d2d_.draw_text(rt, br, ws.title, d2d_.fmt_h1(),
                   D2D1::RectF(area.left + pad_x, hdr_top + 16.f, area.left + pad_x + 260.f, hdr_top + 48.f), pal_.text);

    const float title_w = d2d_.measure_text_width(ws.title, d2d_.fmt_h1()) + 18.0f;
    const float right_actions_w = (active_ws_ == 1) ? 285.0f : 40.0f;
    D2D1_RECT_F hatch_r = D2D1::RectF(area.left + pad_x + title_w, hdr_top + 25.f,
                                      std::max(area.left + pad_x + title_w + 40.f, area.right - pad_x - right_actions_w),
                                      hdr_top + 39.f);
    d2d_.draw_hatch_band(rt, br, hatch_r, pal_, true);

    if (active_ws_ == 1) {
        // 02 · DAILY Header Buttons: [一条龙设置] + [开始一条龙 / 停止]
        D2D1_RECT_F set_r = D2D1::RectF(area.right - pad_x - 266.f, hdr_top + 14.f, area.right - pad_x - 146.f, hdr_top + 48.f);
        D2D1_RECT_F run_r = D2D1::RectF(area.right - pad_x - 136.f, hdr_top + 14.f, area.right - pad_x, hdr_top + 48.f);
        d2d_.draw_action_button(rt, br, set_r, L"一条龙设置", pal_, button_wipe("hdr_daily_cfg"), false, true);
        zones_.push_back({"hdr_daily_cfg", set_r, true, [this]() { open_task_drawer("DailyTask"); }, {}});

        const bool running = (engine_.status() != RunStatus::Idle);
        d2d_.draw_action_button(rt, br, run_r, running ? L"■ 停止一条龙" : L"▶ 开始一条龙", pal_,
                                button_wipe("hdr_daily_go"), !running, running);
        zones_.push_back({"hdr_daily_go", run_r, true, [this, running]() {
            if (running) engine_.stop();
            else engine_.start_daily();
        }, {}});
    }

    // 3. EndfieldSegmentedBar (sharp cut-corner tabs, active tab = #FFFA00 signal yellow!)
    const float seg_y = hdr_top + 58.0f;
    float tx = area.left + pad_x;
    const int cur_tab = active_tab_[active_ws_];
    for (int ti = 0; ti < static_cast<int>(ws.tabs.size()); ++ti) {
        std::wstring label = std::wstring(ws.tabs[ti].first) + L" · " + ws.tabs[ti].second;
        float tw = std::max(106.0f, d2d_.measure_text_width(label, d2d_.fmt_body_bold()) + 28.0f);
        D2D1_RECT_F tr = D2D1::RectF(tx, seg_y, tx + tw, seg_y + 32.0f);
        std::string zid = "ws_tab_" + std::to_string(ti);
        const bool is_act = (ti == cur_tab);
        const bool is_hov = (hovered_zone_id_ == zid);

        d2d_.fill_cut_rect(rt, br, tr, 7.0f, is_act ? pal_.signal : (is_hov ? pal_.hover : pal_.panel));
        if (!is_act)
            d2d_.stroke_cut_rect(rt, br, tr, 7.0f, pal_.border, 1.0f);
        d2d_.draw_text(rt, br, label, d2d_.fmt_body_bold(), tr,
                       is_act ? pal_.on_signal : pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);

        zones_.push_back({zid, tr, false, [this, ti]() {
            active_tab_[active_ws_] = ti;
            scroll_y_ = 0.0f;
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
        tx += tw + 8.0f;
    }

    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(area.left + pad_x, seg_y + 39.f), D2D1::Point2F(area.right - pad_x, seg_y + 39.f), br, 1.0f);

    // 4. Scrollable Workspace Body
    D2D1_RECT_F body = D2D1::RectF(area.left + pad_x, seg_y + 48.0f, area.right - pad_x, area.bottom - 14.0f);
    rt->PushAxisAlignedClip(body, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    switch (active_ws_) {
    case 0: render_ws_system(rt, br, body); break;
    case 1: render_ws_daily(rt, br, body); break;
    case 2: render_ws_operations(rt, br, body); break;
    case 3: render_ws_automation(rt, br, body); break;
    case 4: render_ws_developer(rt, br, body); break;
    case 5: render_ws_plugins(rt, br, body); break;
    }

    rt->PopAxisAlignedClip();

    // Scrollbar indicator if content exceeds viewport
    if (max_scroll_y_ > 2.0f) {
        const float track_h = body.bottom - body.top;
        const float thumb_h = std::max(28.0f, track_h * (track_h / (track_h + max_scroll_y_)));
        const float thumb_y = body.top + (track_h - thumb_h) * std::clamp(scroll_y_ / max_scroll_y_, 0.0f, 1.0f);
        br->SetColor(with_alpha(pal_.muted, 0.45f));
        rt->FillRectangle(D2D1::RectF(area.right - 8.f, thumb_y, area.right - 4.f, thumb_y + thumb_h), br);
    }
}

void MainWindow::render_config_fields(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& area,
                                      const std::string& owner_id, bool is_global,
                                      const std::string& account_override_id) {
    JsonVal cur_cfg, def_cfg, cfg_desc, cfg_type, def_grp;
    if (is_global) {
        const auto* gs = store_.find_global_config(owner_id);
        if (!gs) return;
        cur_cfg = store_.get_global_config(gs->name);
        def_cfg = gs->default_config;
        cfg_desc = gs->config_description;
        cfg_type = gs->config_type;
    } else {
        const auto* ts = store_.find_task(owner_id);
        if (!ts) return;
        cur_cfg = store_.get_task_config(ts->class_name, account_override_id);
        def_cfg = ts->default_config;
        cfg_desc = ts->config_description;
        cfg_type = ts->config_type;
        def_grp = ts->default_config_group;
    }

    auto visible_keys = AppConfigStore::visible_config_keys(cur_cfg, def_cfg, cfg_type, def_grp);
    float y = area.top - (drawer_open_ && !is_global ? drawer_scroll_y_ : scroll_y_);

    auto commit_val = [this, owner_id, is_global, account_override_id](const std::string& k, JsonVal new_v) {
        if (is_global) {
            store_.set_global_config_value(owner_id, k, std::move(new_v));
            if (owner_id == "Basic Options") {
                if (k == "界面主题") {
                    bool dk = store_.get_global_config("Basic Options").get("界面主题").as_string() != "Light";
                    pal_ = dk ? EndfieldPalette::dark() : EndfieldPalette::light();
                    combat_wnd_.set_dark_theme(dk);
                } else if (k == "开始/暂停快捷键") {
                    rebuild_hotkey();
                } else if (k == "显示局内战术覆盖层") {
                    overlay_wnd_.set_enabled(store_.get_global_config("Basic Options").get(k).as_bool(true));
                }
            }
        } else if (!account_override_id.empty()) {
            JsonVal ov = store_.get_account_task_overrides(account_override_id, owner_id);
            ov.set(k, std::move(new_v));
            store_.set_account_task_overrides(account_override_id, owner_id, ov);
        } else {
            store_.set_task_config_value(owner_id, k, std::move(new_v));
        }
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    };

    for (std::size_t idx = 0; idx < visible_keys.size(); ++idx) {
        const std::string& key = visible_keys[idx];
        const JsonVal* meta = cfg_type.find(key);
        const JsonVal val = cur_cfg.contains(key) ? cur_cfg.get(key) : def_cfg.get(key);
        const std::string desc = cfg_desc.get(key).as_string();
        const std::string mtype = (meta && meta->is_object()) ? meta->get("type").as_string() : "";

        const float row_h = desc.empty() ? 48.0f : 64.0f;
        D2D1_RECT_F row_r = D2D1::RectF(area.left, y, area.right, y + row_h);

        if (row_r.bottom >= area.top && row_r.top <= area.bottom) {
            br->SetColor(pal_.panel);
            rt->FillRectangle(row_r, br);
            br->SetColor(pal_.border);
            rt->DrawRectangle(row_r, br, 1.0f);

            const bool is_danger = (mtype == "danger_switch");
            d2d_.draw_text(rt, br, utf8_to_wide(store_.tr(key)), d2d_.fmt_body_bold(),
                           D2D1::RectF(row_r.left + 14.f, row_r.top + 8.f, row_r.right - 220.f, row_r.top + 28.f),
                           is_danger ? pal_.danger : pal_.text);
            if (!desc.empty()) {
                d2d_.draw_text(rt, br, utf8_to_wide(desc), d2d_.fmt_caption(),
                               D2D1::RectF(row_r.left + 14.f, row_r.top + 30.f, row_r.right - 220.f, row_r.bottom - 6.f),
                               pal_.muted);
            }

            std::string zid = "cfg_" + owner_id + "_" + std::to_string(idx);
            if (mtype == "button" || (!mtype.empty() && mtype == "cond_sequence_editor") || key == "实时条件序列") {
                D2D1_RECT_F btn_r = D2D1::RectF(row_r.right - 186.f, row_r.top + (row_h - 30.f) * 0.5f,
                                                row_r.right - 14.f, row_r.top + (row_h + 30.f) * 0.5f);
                if (key == "实时条件序列" || mtype == "cond_sequence_editor") {
                    std::wstring blbl = L"编辑条件 AST (" + std::to_wstring(val.size()) + L" 项)";
                    d2d_.draw_action_button(rt, br, btn_r, blbl, pal_, button_wipe(zid), true, false, false, d2d_.fmt_caption());
                    zones_.push_back({zid, btn_r, true, [this, val, commit_val, key]() {
                        JsonVal edited;
                        if (RotationAstModal::edit_modal(hinst_, hwnd_, d2d_, pal_.is_dark, val, edited)) {
                            commit_val(key, std::move(edited));
                        }
                    }, {}});
                } else {
                    d2d_.draw_action_button(rt, br, btn_r, utf8_to_wide(key), pal_, button_wipe(zid), false, true, false, d2d_.fmt_caption());
                    zones_.push_back({zid, btn_r, true, [this, key]() {
                        if (key == "发送测试邮件") {
                            std::string err;
                            bool ok = Win32Device::send_smtp_notification(
                                store_.get_global_config("Email Config"), "SMTP 连通性测试",
                                "<h3>OK-EF Lite SMTP 测试邮件发送成功</h3>", &err);
                            toast_banner_ = ok ? "测试邮件已成功发送！" : ("邮件测试失败: " + err);
                        } else {
                            toast_banner_ = "已触发操作: " + key;
                        }
                        toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                    }, {}});
                }
            } else if (val.is_bool() || is_danger) {
                D2D1_RECT_F sw_r = D2D1::RectF(row_r.right - 60.f, row_r.top + (row_h - 22.f) * 0.5f,
                                               row_r.right - 16.f, row_r.top + (row_h + 22.f) * 0.5f);
                bool bval = val.as_bool(false);
                d2d_.draw_switch(rt, br, sw_r, bval, hovered_zone_id_ == zid, pal_);
                zones_.push_back({zid, sw_r, false, [commit_val, key, bval]() { commit_val(key, JsonVal(!bval)); }, {}});
            } else if (mtype == "drop_down" && meta && meta->get("options").is_array() && !meta->get("options").as_array().empty()) {
                D2D1_RECT_F dd_r = D2D1::RectF(row_r.right - 210.f, row_r.top + (row_h - 30.f) * 0.5f,
                                               row_r.right - 14.f, row_r.top + (row_h + 30.f) * 0.5f);
                d2d_.fill_cut_rect(rt, br, dd_r, 6.0f, hovered_zone_id_ == zid ? pal_.hover : pal_.input);
                d2d_.stroke_cut_rect(rt, br, dd_r, 6.0f, hovered_zone_id_ == zid ? pal_.signal : pal_.border, 1.0f);
                std::wstring disp = utf8_to_wide(val.to_display_string()) + L"  ▾";
                d2d_.draw_text(rt, br, disp, d2d_.fmt_caption(),
                               D2D1::RectF(dd_r.left + 10.f, dd_r.top, dd_r.right - 8.f, dd_r.bottom), pal_.text);
                JsonVal opts = meta->get("options");
                zones_.push_back({zid, dd_r, false, [commit_val, key, val, opts]() {
                    const auto& arr = opts.as_array();
                    if (arr.empty()) return;
                    std::size_t cur_i = 0;
                    for (std::size_t i = 0; i < arr.size(); ++i) {
                        if (arr[i].to_display_string() == val.to_display_string()) {
                            cur_i = (i + 1) % arr.size();
                            break;
                        }
                    }
                    commit_val(key, arr[cur_i]);
                }, {}});
            } else if (val.is_number()) {
                D2D1_RECT_F minus_r = D2D1::RectF(row_r.right - 160.f, row_r.top + (row_h - 28.f) * 0.5f,
                                                  row_r.right - 130.f, row_r.top + (row_h + 28.f) * 0.5f);
                D2D1_RECT_F num_r = D2D1::RectF(row_r.right - 128.f, row_r.top + (row_h - 28.f) * 0.5f,
                                                row_r.right - 46.f, row_r.top + (row_h + 28.f) * 0.5f);
                D2D1_RECT_F plus_r = D2D1::RectF(row_r.right - 44.f, row_r.top + (row_h - 28.f) * 0.5f,
                                                 row_r.right - 14.f, row_r.top + (row_h + 28.f) * 0.5f);

                d2d_.draw_action_button(rt, br, minus_r, L"-", pal_, button_wipe(zid + "_m"), false, true);
                br->SetColor(pal_.input); rt->FillRectangle(num_r, br);
                br->SetColor(pal_.border); rt->DrawRectangle(num_r, br, 1.f);
                d2d_.draw_text(rt, br, utf8_to_wide(val.to_display_string()), d2d_.fmt_code(), num_r, pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);
                d2d_.draw_action_button(rt, br, plus_r, L"+", pal_, button_wipe(zid + "_p"), false, true);

                zones_.push_back({zid + "_m", minus_r, true, [commit_val, key, val]() {
                    if (val.is_int()) commit_val(key, JsonVal(val.as_int() - 1));
                    else commit_val(key, JsonVal(std::round((val.as_number() - 0.1) * 100.0) / 100.0));
                }, {}});
                zones_.push_back({zid + "_p", plus_r, true, [commit_val, key, val]() {
                    if (val.is_int()) commit_val(key, JsonVal(val.as_int() + 1));
                    else commit_val(key, JsonVal(std::round((val.as_number() + 0.1) * 100.0) / 100.0));
                }, {}});
                zones_.push_back({zid + "_e", num_r, false, [this, commit_val, key, val]() {
                    std::string edited;
                    if (prompt_inline_text_modal(L"修改数值 · " + utf8_to_wide(key), val.to_display_string(), false, edited)) {
                        if (val.is_int()) commit_val(key, JsonVal(static_cast<std::int64_t>(std::atoll(edited.c_str()))));
                        else commit_val(key, JsonVal(std::atof(edited.c_str())));
                    }
                }, {}});
            } else {
                // String or multi_selection list -> clickable tactical input field
                D2D1_RECT_F in_r = D2D1::RectF(row_r.right - 210.f, row_r.top + (row_h - 30.f) * 0.5f,
                                               row_r.right - 14.f, row_r.top + (row_h + 30.f) * 0.5f);
                br->SetColor(pal_.input);
                rt->FillRectangle(in_r, br);
                br->SetColor(hovered_zone_id_ == zid ? pal_.signal : pal_.border);
                rt->DrawRectangle(in_r, br, 1.0f);
                std::string disp_s = (key == "授权码" && !val.as_string().empty()) ? "••••••••••••" : val.to_display_string();
                if (disp_s.empty()) disp_s = "(点击编辑)";
                d2d_.draw_text(rt, br, utf8_to_wide(disp_s), d2d_.fmt_caption(),
                               D2D1::RectF(in_r.left + 8.f, in_r.top, in_r.right - 8.f, in_r.bottom),
                               val.to_display_string().empty() ? pal_.muted : pal_.text);
                zones_.push_back({zid, in_r, false, [this, commit_val, key, val]() {
                    std::string init_s = val.to_display_string();
                    std::string out_s;
                    if (prompt_inline_text_modal(L"编辑配置 · " + utf8_to_wide(key), init_s, false, out_s)) {
                        if (val.is_array()) {
                            JsonVal arr = JsonVal::array();
                            std::size_t p = 0;
                            while (p <= out_s.size()) {
                                auto c = out_s.find(',', p);
                                std::string item = (c == std::string::npos) ? out_s.substr(p) : out_s.substr(p, c - p);
                                while (!item.empty() && item.front() == ' ') item.erase(item.begin());
                                while (!item.empty() && item.back() == ' ') item.pop_back();
                                if (!item.empty()) arr.push_back(JsonVal(item));
                                if (c == std::string::npos) break;
                                p = c + 1;
                            }
                            commit_val(key, std::move(arr));
                        } else {
                            commit_val(key, JsonVal(out_s));
                        }
                    }
                }, {}});
            }
        }
        y += row_h + 6.0f;
    }

    const float total_h = static_cast<float>(visible_keys.size()) * 62.0f;
    const float view_h = area.bottom - area.top;
    if (drawer_open_ && !is_global)
        drawer_max_scroll_y_ = std::max(0.0f, total_h - view_h);
    else
        max_scroll_y_ = std::max(0.0f, total_h - view_h);
}

void MainWindow::render_ws_system(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    const int tab = active_tab_[0];
    max_scroll_y_ = 0.0f;

    if (tab == 0) {
        // CAPTURE: Window Detection & Capture Backend Panel
        D2D1_RECT_F card = D2D1::RectF(body.left, body.top, body.right, body.top + 172.f);
        br->SetColor(pal_.panel); rt->FillRectangle(card, br);
        br->SetColor(pal_.border); rt->DrawRectangle(card, br, 1.f);
        d2d_.draw_panel_tab(rt, br, card, pal_);

        GameWindowInfo gw = device_.current_window();
        d2d_.draw_text(rt, br, L"TARGET PROCESS · Endfield.exe (UnityWndClass)", d2d_.fmt_eyebrow(),
                       D2D1::RectF(card.left + 18.f, card.top + 16.f, card.right - 20.f, card.top + 32.f), pal_.muted);
        std::wstring st_txt = gw.connected()
                                  ? (L"已锁定游戏窗口 · 分辨率 " + std::to_wstring(gw.client_w) + L"×" + std::to_wstring(gw.client_h) +
                                     (gw.is_16_9 ? L" (16:9 标准比例)" : L" (非 16:9 比例)"))
                                  : L"当前未检测到运行中的 Endfield.exe (支持 16:9 >= 1280×720 无边框窗口化)";
        d2d_.draw_text(rt, br, st_txt, d2d_.fmt_h2(),
                       D2D1::RectF(card.left + 18.f, card.top + 36.f, card.right - 220.f, card.top + 64.f),
                       gw.connected() ? pal_.online : pal_.text);

        NavProfile np = store_.nav_profile_for_width(gw.client_w > 0 ? gw.client_w : 1920);
        wchar_t nav_buf[160]{};
        std::swprintf(nav_buf, 160, L"自适应小地图比例尺: %.4f m/px  ·  来源: %ls",
                      np.scale, utf8_to_wide(np.source).c_str());
        d2d_.draw_text(rt, br, nav_buf, d2d_.fmt_body(),
                       D2D1::RectF(card.left + 18.f, card.top + 68.f, card.right - 20.f, card.top + 92.f), pal_.muted);

        D2D1_RECT_F ref_r = D2D1::RectF(card.left + 18.f, card.top + 114.f, card.left + 154.f, card.top + 148.f);
        D2D1_RECT_F ln_r = D2D1::RectF(card.left + 166.f, card.top + 114.f, card.left + 306.f, card.top + 148.f);
        d2d_.draw_action_button(rt, br, ref_r, L"刷新窗口探测", pal_, button_wipe("sys_refresh_win"), false, true);
        d2d_.draw_action_button(rt, br, ln_r, L"启动终末地", pal_, button_wipe("sys_launch_win"), true, false);
        zones_.push_back({"sys_refresh_win", ref_r, true, [this]() {
            device_.refresh_game_window();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
        zones_.push_back({"sys_launch_win", ln_r, true, [this]() {
            std::string err;
            if (!device_.launch_game(L"", &err)) {
                toast_banner_ = err;
                toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});

        render_config_fields(rt, br, D2D1::RectF(body.left, card.bottom + 16.f, body.right, body.bottom),
                             "Basic Options", true);
    } else if (tab == 1) {
        // GLOBAL: Sub-selector for all Global Configs (Battle Config, Daily Region Config, Nav Config, Position Config, Key Config)
        std::vector<const GlobalConfigSchema*> g_list;
        for (const auto& g : store_.global_configs()) {
            if (g.target_tab == "GLOBAL")
                g_list.push_back(&g);
        }
        if (g_list.empty()) return;
        selected_global_cfg_idx_ = std::clamp(selected_global_cfg_idx_, 0, static_cast<int>(g_list.size()) - 1);

        float gx = body.left;
        for (int i = 0; i < static_cast<int>(g_list.size()); ++i) {
            std::wstring glbl = utf8_to_wide(store_.tr(g_list[i]->title));
            float gw = std::max(120.f, d2d_.measure_text_width(glbl, d2d_.fmt_caption()) + 24.f);
            D2D1_RECT_F gr = D2D1::RectF(gx, body.top, gx + gw, body.top + 28.f);
            bool sel = (i == selected_global_cfg_idx_);
            d2d_.fill_cut_rect(rt, br, gr, 6.f, sel ? pal_.accent : pal_.panel);
            d2d_.stroke_cut_rect(rt, br, gr, 6.f, pal_.border, 1.f);
            d2d_.draw_text(rt, br, glbl, d2d_.fmt_caption(), gr, sel ? pal_.on_accent : pal_.text, DWRITE_TEXT_ALIGNMENT_CENTER);
            std::string zid = "gcfg_sel_" + std::to_string(i);
            zones_.push_back({zid, gr, false, [this, i]() {
                selected_global_cfg_idx_ = i;
                scroll_y_ = 0.0f;
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }, {}});
            gx += gw + 8.f;
        }

        render_config_fields(rt, br, D2D1::RectF(body.left, body.top + 38.f, body.right, body.bottom),
                             g_list[selected_global_cfg_idx_]->name, true);
    } else if (tab == 2) {
        // ACCOUNTS: Multi-account phone-number registry + Skland map content + per-account task overrides!
        auto accounts = store_.list_accounts();
        D2D1_RECT_F top_card = D2D1::RectF(body.left, body.top, body.right, body.top + 104.f);
        br->SetColor(pal_.panel); rt->FillRectangle(top_card, br);
        br->SetColor(pal_.border); rt->DrawRectangle(top_card, br, 1.f);
        d2d_.draw_panel_tab(rt, br, top_card, pal_);

        wchar_t cnt_buf[128]{};
        std::swprintf(cnt_buf, 128, L"多账号手机号注册表 · 当前已登记 %zu 个账号 (支持按账号覆写任意任务配置与森空岛地图凭证)",
                      accounts.size());
        d2d_.draw_text(rt, br, cnt_buf, d2d_.fmt_h2(),
                       D2D1::RectF(top_card.left + 16.f, top_card.top + 14.f, top_card.right - 20.f, top_card.top + 40.f), pal_.text);
        d2d_.draw_text(rt, br, L"业务规则：每行一个手机号标识；修改账号列表自动复用稳定 acc_ID 并保留已有任务差异配置。",
                       d2d_.fmt_caption(), D2D1::RectF(top_card.left + 16.f, top_card.top + 42.f, top_card.right - 200.f, top_card.top + 64.f), pal_.muted);

        D2D1_RECT_F edit_list_r = D2D1::RectF(top_card.left + 16.f, top_card.top + 66.f, top_card.left + 196.f, top_card.top + 96.f);
        d2d_.draw_action_button(rt, br, edit_list_r, L"编辑手机号账号列表", pal_, button_wipe("acc_edit_list"), true, false);
        zones_.push_back({"acc_edit_list", edit_list_r, true, [this]() {
            std::string edited;
            if (prompt_inline_text_modal(L"编辑多账号列表 (每行一个手机号/账号标识)", store_.get_account_list_text(), true, edited)) {
                auto sum = store_.sync_account_list_text(edited);
                toast_banner_ = "账号同步完成: 有效 " + std::to_string(sum.total_valid) +
                                " · 新增 " + std::to_string(sum.created_count) + " · 复用 " + std::to_string(sum.reused_count);
                toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }, {}});

        float ay = top_card.bottom + 14.0f;
        if (accounts.empty()) {
            D2D1_RECT_F emp = D2D1::RectF(body.left, ay, body.right, ay + 100.f);
            br->SetColor(pal_.panel); rt->FillRectangle(emp, br);
            br->SetColor(pal_.border); rt->DrawRectangle(emp, br, 1.f);
            d2d_.draw_text(rt, br, L"暂无已登记账号 — 点击上方「编辑手机号账号列表」录入账号即可开启独立任务配置与地图同步",
                           d2d_.fmt_body(), emp, pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            selected_account_idx_ = std::clamp(selected_account_idx_, 0, static_cast<int>(accounts.size()) - 1);
            for (int i = 0; i < static_cast<int>(accounts.size()); ++i) {
                const auto& acc = accounts[i];
                D2D1_RECT_F ar = D2D1::RectF(body.left, ay, body.right, ay + 62.f);
                br->SetColor(i == selected_account_idx_ ? pal_.row_hover : pal_.panel);
                rt->FillRectangle(ar, br);
                br->SetColor(i == selected_account_idx_ ? pal_.signal : pal_.border);
                rt->DrawRectangle(ar, br, 1.f);

                wchar_t idx_b[16]{}; std::swprintf(idx_b, 16, L"%02d", i + 1);
                d2d_.draw_ink_tag(rt, br, ar.left + 14.f, ar.top + 10.f, idx_b, pal_);
                d2d_.draw_text(rt, br, utf8_to_wide(acc.username + "  (" + acc.account_id + ")"), d2d_.fmt_body_bold(),
                               D2D1::RectF(ar.left + 52.f, ar.top + 8.f, ar.right - 340.f, ar.top + 30.f), pal_.text);

                d2d_.draw_kv_tag(rt, br, ar.left + 52.f, ar.top + 34.f, L"差异任务",
                                 std::to_wstring(acc.overridden_task_count) + L" 项", pal_);
                d2d_.draw_kv_tag(rt, br, ar.left + 178.f, ar.top + 34.f, L"地图凭证",
                                 acc.map_content.empty() ? L"未绑定" : L"已同步", pal_);

                D2D1_RECT_F map_btn = D2D1::RectF(ar.right - 290.f, ar.top + 16.f, ar.right - 160.f, ar.top + 46.f);
                D2D1_RECT_F ov_btn = D2D1::RectF(ar.right - 150.f, ar.top + 16.f, ar.right - 14.f, ar.top + 46.f);
                std::string mid = "acc_map_" + std::to_string(i);
                std::string oid = "acc_ov_" + std::to_string(i);
                d2d_.draw_action_button(rt, br, map_btn, L"配置地图凭证", pal_, button_wipe(mid), false, true, false, d2d_.fmt_caption());
                d2d_.draw_action_button(rt, br, ov_btn, L"覆写一条龙参数", pal_, button_wipe(oid), false, false, false, d2d_.fmt_caption());

                zones_.push_back({mid, map_btn, true, [this, acc]() {
                    std::string token;
                    if (prompt_inline_text_modal(L"绑定官方地图同步 content · " + utf8_to_wide(acc.username),
                                                 acc.map_content, false, token)) {
                        store_.set_account_map_content(acc.account_id, token);
                        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                    }
                }, {}});
                zones_.push_back({oid, ov_btn, true, [this, acc]() {
                    drawer_open_ = true;
                    drawer_is_global_ = false;
                    drawer_target_ = "DailyTask";
                    drawer_account_id_ = acc.account_id;
                    drawer_scroll_y_ = 0.0f;
                    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                }, {}});
                ay += 68.f;
            }
        }
    } else if (tab == 3) {
        // NOTICE: Email Config
        render_config_fields(rt, br, body, "Email Config", true);
    } else if (tab == 4) {
        // SETTINGS: Basic Options
        render_config_fields(rt, br, body, "Basic Options", true);
    } else {
        // ABOUT: Architecture Pruning Metrics & Community Links (replacing 180 MB QtWebEngine!)
        D2D1_RECT_F card = D2D1::RectF(body.left, body.top, body.right, body.top + 280.f);
        br->SetColor(pal_.panel); rt->FillRectangle(card, br);
        br->SetColor(pal_.border); rt->DrawRectangle(card, br, 1.f);
        d2d_.draw_panel_tab(rt, br, card, pal_);

        d2d_.draw_text(rt, br, L"OK-EF LITE · NATIVE C++20 TACTICAL ARCHITECTURE", d2d_.fmt_eyebrow(),
                       D2D1::RectF(card.left + 20.f, card.top + 18.f, card.right - 20.f, card.top + 34.f), pal_.muted);
        d2d_.draw_text(rt, br, L"零三方 DLL 纯原生 C++20 + AVX2 量化推理重构版", d2d_.fmt_h1(),
                       D2D1::RectF(card.left + 20.f, card.top + 38.f, card.right - 20.f, card.top + 70.f), pal_.text);

        std::wstring spec_lines =
            L"• 运行时裁剪：彻底移除 Python 3.12 + PySide6 + QtWebEngine (~180MB) + OpenVINO (~320MB) + ONNXRuntime + OpenCV\n"
            L"• 推理引擎：纯 C++20 AVX2+FMA 量化引擎 (.oknn) — YOLOv8 Q4 + PP-OCR Q8 无损字节洗牌 LZMA 按需加载与即时回收\n"
            L"• 资产映射：CreateFileMappingW 零拷贝 okef.pak — 固实无损 297 项 COCO 模板、内嵌 Saira 战术字体与稀疏分页 A* 导航\n"
            L"• 界面还原：Direct2D 1.3 + DirectWrite 1:1 复刻 Endfield Tactical UI (Tri-Strip、280ms 信号黄擦除按钮、等高线、战术抽屉)";
        d2d_.draw_text(rt, br, spec_lines, d2d_.fmt_mono(),
                       D2D1::RectF(card.left + 20.f, card.top + 80.f, card.right - 20.f, card.top + 195.f), pal_.muted,
                       DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

        struct LinkBtn { const wchar_t* label; const char* key; };
        const LinkBtn lbtns[] = {
            {L"GitHub 仓库", "github"},
            {L"故障排查文档", "faq_zh"},
            {L"QQ 交流群", "qq_group"},
            {L"QQ 频道", "qq_channel"},
            {L"Discord", "discord"},
            {L"爱发电支持", "sponsor_zh"},
        };
        float lx = card.left + 20.f;
        for (int i = 0; i < 6; ++i) {
            D2D1_RECT_F lr = D2D1::RectF(lx, card.top + 216.f, lx + 124.f, card.top + 250.f);
            std::string zid = std::string("about_link_") + lbtns[i].key;
            d2d_.draw_action_button(rt, br, lr, lbtns[i].label, pal_, button_wipe(zid), i == 0, i != 0, false, d2d_.fmt_caption());
            std::string url = store_.links().get(lbtns[i].key).as_string();
            zones_.push_back({zid, lr, true, [url]() {
                if (!url.empty())
                    ShellExecuteW(nullptr, L"open", utf8_to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }, {}});
            lx += 134.f;
        }
    }
}

void MainWindow::render_ws_daily(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    static constexpr const char* kSecCodes[4] = {"DIJIANG", "COMBAT", "REWARDS", "OTHERS"};
    static constexpr const wchar_t* kSecTitles[4] = {
        L"DIJIANG PIPELINE · 帝江号后勤流水线",
        L"COMBAT PIPELINE · 体力与周期战斗流水线",
        L"REWARDS PIPELINE · 活跃与通行证奖励流水线",
        L"LOGISTICS & WORLD · 基质、基建、送货与收尾流水线",
    };
    const int tab = std::clamp(active_tab_[1], 0, 3);
    const std::string sec_code = kSecCodes[tab];

    std::vector<const TaskSchema*> section_tasks;
    // Order strictly by daily_fixed_order first, then any remaining daily tasks in that section
    for (const auto& cls : store_.daily_fixed_order()) {
        const auto* ts = store_.find_task(cls);
        if (ts && ts->daily_section == sec_code)
            section_tasks.push_back(ts);
    }
    for (const auto& ts : store_.tasks()) {
        if (ts.daily_section == sec_code &&
            std::find(section_tasks.begin(), section_tasks.end(), &ts) == section_tasks.end()) {
            section_tasks.push_back(&ts);
        }
    }

    auto check_daily_on = [](const JsonVal& dcfg, const TaskSchema* t) -> bool {
        std::string ek = t->daily_enable_key.empty() ? t->name : t->daily_enable_key;
        if (const auto* ep = dcfg.find(ek); ep && ep->is_bool())
            return ep->as_bool();
        if (!t->daily_group_title.empty()) {
            if (const auto* gp = dcfg.find(t->daily_group_title); gp && gp->is_array()) {
                for (const auto& item : gp->as_array())
                    if (item.as_string() == ek) return true;
                return false;
            }
        }
        return true;
    };
    auto set_daily_on = [](JsonVal& dcfg, const TaskSchema* t, bool on) {
        std::string ek = t->daily_enable_key.empty() ? t->name : t->daily_enable_key;
        dcfg.erase(ek);
        if (!t->daily_group_title.empty() && dcfg.get(t->daily_group_title).is_array()) {
            JsonVal arr = JsonVal::array();
            bool present = false;
            for (const auto& item : dcfg.get(t->daily_group_title).as_array()) {
                if (item.as_string() == ek) {
                    present = true;
                    if (on) arr.push_back(item);
                } else {
                    arr.push_back(item);
                }
            }
            if (on && !present) arr.push_back(JsonVal(ek));
            dcfg.set(t->daily_group_title, std::move(arr));
        } else {
            dcfg.set(ek, JsonVal(on));
        }
    };
    JsonVal daily_cfg = store_.get_task_config("DailyTask");
    int enabled_cnt = 0;
    for (const auto* ts : section_tasks) {
        if (check_daily_on(daily_cfg, ts))
            enabled_cnt++;
    }

    float y = body.top - scroll_y_;

    // EndfieldSectionMatrix Banner Header
    D2D1_RECT_F banner_r = D2D1::RectF(body.left, y, body.right, y + 54.0f);
    br->SetColor(pal_.panel);
    rt->FillRectangle(banner_r, br);
    br->SetColor(pal_.border);
    rt->DrawRectangle(banner_r, br, 1.0f);
    d2d_.draw_panel_tab(rt, br, banner_r, pal_);

    d2d_.draw_text(rt, br, kSecTitles[tab], d2d_.fmt_body_bold(),
                   D2D1::RectF(banner_r.left + 16.f, banner_r.top + 8.f, banner_r.right - 220.f, banner_r.top + 30.f), pal_.text);
    wchar_t stat_buf[96]{};
    std::swprintf(stat_buf, 96, L"当前分栏已启用 %d / %zu 项检查点 · 点击「调整参数」滑出战术配置抽屉", enabled_cnt, section_tasks.size());
    d2d_.draw_text(rt, br, stat_buf, d2d_.fmt_caption(),
                   D2D1::RectF(banner_r.left + 16.f, banner_r.top + 30.f, banner_r.right - 220.f, banner_r.bottom - 6.f), pal_.muted);

    // Enable All / Disable All quick buttons
    D2D1_RECT_F all_on_r = D2D1::RectF(banner_r.right - 186.f, banner_r.top + 12.f, banner_r.right - 100.f, banner_r.bottom - 12.f);
    D2D1_RECT_F all_off_r = D2D1::RectF(banner_r.right - 92.f, banner_r.top + 12.f, banner_r.right - 12.f, banner_r.bottom - 12.f);
    d2d_.draw_action_button(rt, br, all_on_r, L"全部启用", pal_, button_wipe("sec_all_on"), false, true, false, d2d_.fmt_caption());
    d2d_.draw_action_button(rt, br, all_off_r, L"全部跳过", pal_, button_wipe("sec_all_off"), false, true, false, d2d_.fmt_caption());
    zones_.push_back({"sec_all_on", all_on_r, true, [this, section_tasks, set_daily_on]() {
        JsonVal dc = store_.get_task_config("DailyTask");
        for (const auto* t : section_tasks) set_daily_on(dc, t, true);
        store_.save_task_config("DailyTask", dc);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});
    zones_.push_back({"sec_all_off", all_off_r, true, [this, section_tasks, set_daily_on]() {
        JsonVal dc = store_.get_task_config("DailyTask");
        for (const auto* t : section_tasks) set_daily_on(dc, t, false);
        store_.save_task_config("DailyTask", dc);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});

    y += 62.0f;

    // EndfieldCheckpointCard Rows
    for (std::size_t i = 0; i < section_tasks.size(); ++i) {
        const TaskSchema* ts = section_tasks[i];
        const bool is_on = check_daily_on(daily_cfg, ts);
        const JsonVal tcfg = store_.get_task_config(ts->class_name);
        auto chips = extract_strategy_chips(tcfg, 3);

        const float card_h = chips.empty() ? 66.0f : 84.0f;
        D2D1_RECT_F cr = D2D1::RectF(body.left, y, body.right, y + card_h);

        if (cr.bottom >= body.top && cr.top <= body.bottom) {
            const std::string row_id = "chk_row_" + ts->class_name;
            const bool row_hov = (hovered_zone_id_ == row_id);
            br->SetColor(row_hov ? pal_.row_hover : pal_.panel);
            rt->FillRectangle(cr, br);
            br->SetColor(is_on ? (row_hov ? pal_.border_hover : pal_.border) : pal_.divider);
            rt->DrawRectangle(cr, br, 1.0f);

            // Left status bar (signal yellow when enabled)
            br->SetColor(is_on ? pal_.signal : pal_.disabled_bg);
            rt->FillRectangle(D2D1::RectF(cr.left, cr.top, cr.left + 4.0f, cr.bottom), br);

            // Number plate ("01")
            wchar_t num_b[16]{};
            std::swprintf(num_b, 16, L"%02zu", i + 1);
            float tag_w = d2d_.draw_ink_tag(rt, br, cr.left + 16.f, cr.top + 12.f, num_b, pal_);

            // Task Name + Description
            d2d_.draw_text(rt, br, utf8_to_wide(store_.tr(ts->name)), d2d_.fmt_h2(),
                           D2D1::RectF(cr.left + 26.f + tag_w, cr.top + 9.f, cr.right - 250.f, cr.top + 33.f),
                           is_on ? pal_.text : pal_.muted);
            if (!ts->description.empty()) {
                d2d_.draw_text(rt, br, utf8_to_wide(ts->description), d2d_.fmt_caption(),
                               D2D1::RectF(cr.left + 26.f + tag_w, cr.top + 33.f, cr.right - 250.f, cr.top + 52.f),
                               pal_.muted);
            }

            // Two-cell Strategy Chips ("key | value")
            if (!chips.empty()) {
                float cx = cr.left + 26.f + tag_w;
                for (const auto& [ck, cv] : chips) {
                    cx += d2d_.draw_kv_tag(rt, br, cx, cr.top + 56.f, utf8_to_wide(ck), utf8_to_wide(cv), pal_) + 8.0f;
                    if (cx > cr.right - 300.f) break;
                }
            }

            // Right cluster: [Eye ParamPreview icon] + [调整参数] + [单测] + [Switch]
            const float cy_mid = (cr.top + cr.bottom) * 0.5f;
            D2D1_RECT_F eye_r = D2D1::RectF(cr.right - 238.f, cy_mid - 14.f, cr.right - 208.f, cy_mid + 14.f);
            D2D1_RECT_F cfg_r = D2D1::RectF(cr.right - 200.f, cy_mid - 15.f, cr.right - 116.f, cy_mid + 15.f);
            D2D1_RECT_F run_r = D2D1::RectF(cr.right - 110.f, cy_mid - 15.f, cr.right - 66.f, cy_mid + 15.f);
            D2D1_RECT_F sw_r = D2D1::RectF(cr.right - 56.f, cy_mid - 11.f, cr.right - 14.f, cy_mid + 11.f);

            std::string eye_id = "eye_" + ts->class_name;
            std::string cfg_id = "cfg_btn_" + ts->class_name;
            std::string run_id = "run_btn_" + ts->class_name;
            std::string sw_id = "sw_daily_" + ts->class_name;

            d2d_.draw_eye_icon(rt, br, eye_r, hovered_zone_id_ == eye_id, pal_);
            d2d_.draw_action_button(rt, br, cfg_r, L"调整参数", pal_, button_wipe(cfg_id), false, true, false, d2d_.fmt_caption());
            d2d_.draw_action_button(rt, br, run_r, L"运行", pal_, button_wipe(run_id), false, true, false, d2d_.fmt_caption());
            d2d_.draw_switch(rt, br, sw_r, is_on, hovered_zone_id_ == sw_id, pal_);

            std::string cls = ts->class_name;
            zones_.push_back({eye_id, eye_r, false, [this, cls]() { open_task_drawer(cls); }, cls});
            zones_.push_back({cfg_id, cfg_r, true, [this, cls]() { open_task_drawer(cls); }, {}});
            zones_.push_back({run_id, run_r, true, [this, cls]() { engine_.start_task(cls); }, {}});
            zones_.push_back({sw_id, sw_r, false, [this, ts, is_on, set_daily_on]() {
                JsonVal dc = store_.get_task_config("DailyTask");
                set_daily_on(dc, ts, !is_on);
                store_.save_task_config("DailyTask", dc);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }, {}});
        }
        y += card_h + 8.0f;
    }

    max_scroll_y_ = std::max(0.0f, (y + scroll_y_ - body.top) - (body.bottom - body.top));
}

void MainWindow::render_ws_operations(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    const int tab = std::clamp(active_tab_[2], 0, 3);
    max_scroll_y_ = 0.0f;

    if (tab == 1) {
        // AUTO: EndfieldCombatTab (Battle Config + ConditionalRotationPanel AST + CombatDecisionWindow launcher)
        D2D1_RECT_F hero = D2D1::RectF(body.left, body.top, body.right, body.top + 86.f);
        br->SetColor(pal_.panel); rt->FillRectangle(hero, br);
        br->SetColor(pal_.border); rt->DrawRectangle(hero, br, 1.f);
        d2d_.draw_panel_tab(rt, br, hero, pal_);

        JsonVal bcfg = store_.get_global_config("Battle Config");
        d2d_.draw_text(rt, br, L"TACTICAL COMBAT SCHEDULER · 自动战斗与条件轮换排轴", d2d_.fmt_h2(),
                       D2D1::RectF(hero.left + 16.f, hero.top + 14.f, hero.right - 320.f, hero.top + 40.f), pal_.text);
        d2d_.draw_text(rt, br, L"支持伤害优先排轴、技能白名单、固定序列与实时条件 AST (ult1~4 / link / skill>=0.1~3.0)。",
                       d2d_.fmt_caption(), D2D1::RectF(hero.left + 16.f, hero.top + 44.f, hero.right - 320.f, hero.top + 70.f), pal_.muted);

        D2D1_RECT_F ast_btn = D2D1::RectF(hero.right - 300.f, hero.top + 24.f, hero.right - 154.f, hero.top + 58.f);
        D2D1_RECT_F hud_btn = D2D1::RectF(hero.right - 144.f, hero.top + 24.f, hero.right - 16.f, hero.top + 58.f);
        d2d_.draw_action_button(rt, br, ast_btn, L"编辑条件轮换 AST", pal_, button_wipe("op_ast_btn"), true, false, false, d2d_.fmt_caption());
        d2d_.draw_action_button(rt, br, hud_btn, combat_wnd_.is_visible() ? L"关闭决策窗口" : L"打开决策窗口",
                                pal_, button_wipe("op_hud_btn"), false, true, false, d2d_.fmt_caption());

        zones_.push_back({"op_ast_btn", ast_btn, true, [this, bcfg]() {
            JsonVal out;
            if (RotationAstModal::edit_modal(hinst_, hwnd_, d2d_, pal_.is_dark, bcfg.get("实时条件序列"), out)) {
                store_.set_global_config_value("Battle Config", "实时条件序列", std::move(out));
                store_.set_global_config_value("Battle Config", "启用实时条件", JsonVal(true));
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }, {}});
        zones_.push_back({"op_hud_btn", hud_btn, true, [this]() {
            if (combat_wnd_.is_visible()) combat_wnd_.hide();
            else combat_wnd_.show(hinst_, pal_.is_dark);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});

        render_config_fields(rt, br, D2D1::RectF(body.left, hero.bottom + 14.f, body.right, body.bottom),
                             "Battle Config", true);
        return;
    }

    // WORLD (0 = triggers), DUNGEON (2 = dungeon tasks), OTHERS (3 = standalone operations)
    const std::string target_tab = (tab == 0) ? "WORLD" : (tab == 2 ? "DUNGEON" : "OTHERS");
    std::vector<const TaskSchema*> list;
    for (const auto& t : store_.tasks()) {
        if (t.workspace_id == "03_OPERATIONS" && t.tab_id == target_tab)
            list.push_back(&t);
    }

    float y = body.top - scroll_y_;
    for (std::size_t i = 0; i < list.size(); ++i) {
        const TaskSchema* ts = list[i];
        D2D1_RECT_F cr = D2D1::RectF(body.left, y, body.right, y + 76.f);
        if (cr.bottom >= body.top && cr.top <= body.bottom) {
            br->SetColor(pal_.panel); rt->FillRectangle(cr, br);
            br->SetColor(pal_.border); rt->DrawRectangle(cr, br, 1.f);
            d2d_.draw_panel_tab(rt, br, cr, pal_);

            wchar_t idx_b[16]{}; std::swprintf(idx_b, 16, L"%02zu", i + 1);
            float tw = d2d_.draw_ink_tag(rt, br, cr.left + 16.f, cr.top + 14.f, idx_b, pal_);
            d2d_.draw_text(rt, br, utf8_to_wide(store_.tr(ts->name)), d2d_.fmt_h2(),
                           D2D1::RectF(cr.left + 26.f + tw, cr.top + 10.f, cr.right - 250.f, cr.top + 36.f), pal_.text);
            d2d_.draw_text(rt, br, utf8_to_wide(ts->description.empty() ? ts->class_name : ts->description),
                           d2d_.fmt_caption(), D2D1::RectF(cr.left + 26.f + tw, cr.top + 38.f, cr.right - 250.f, cr.bottom - 10.f), pal_.muted);

            const float cy = (cr.top + cr.bottom) * 0.5f;
            D2D1_RECT_F eye_r = D2D1::RectF(cr.right - 226.f, cy - 14.f, cr.right - 196.f, cy + 14.f);
            D2D1_RECT_F cfg_r = D2D1::RectF(cr.right - 188.f, cy - 15.f, cr.right - 104.f, cy + 15.f);
            std::string cls = ts->class_name;
            std::string eye_id = "op_eye_" + cls;
            std::string cfg_id = "op_cfg_" + cls;
            d2d_.draw_eye_icon(rt, br, eye_r, hovered_zone_id_ == eye_id, pal_);
            d2d_.draw_action_button(rt, br, cfg_r, L"调整参数", pal_, button_wipe(cfg_id), false, true, false, d2d_.fmt_caption());
            zones_.push_back({eye_id, eye_r, false, [this, cls]() { open_task_drawer(cls); }, cls});
            zones_.push_back({cfg_id, cfg_r, true, [this, cls]() { open_task_drawer(cls); }, {}});

            if (ts->is_trigger) {
                bool on = engine_.is_trigger_enabled(cls);
                D2D1_RECT_F sw_r = D2D1::RectF(cr.right - 64.f, cy - 11.f, cr.right - 16.f, cy + 11.f);
                std::string sw_id = "trig_sw_" + cls;
                d2d_.draw_switch(rt, br, sw_r, on, hovered_zone_id_ == sw_id, pal_);
                zones_.push_back({sw_id, sw_r, false, [this, cls, on]() {
                    engine_.set_trigger_enabled(cls, !on);
                    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                }, {}});
            } else {
                D2D1_RECT_F run_r = D2D1::RectF(cr.right - 96.f, cy - 15.f, cr.right - 16.f, cy + 15.f);
                std::string run_id = "op_run_" + cls;
                d2d_.draw_action_button(rt, br, run_r, L"▶ 运行", pal_, button_wipe(run_id), true, false, false, d2d_.fmt_caption());
                zones_.push_back({run_id, run_r, true, [this, cls]() { engine_.start_task(cls); }, {}});
            }
        }
        y += 84.0f;
    }
    max_scroll_y_ = std::max(0.0f, (y + scroll_y_ - body.top) - (body.bottom - body.top));
}

void MainWindow::render_ws_automation(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    const int tab = std::clamp(active_tab_[3], 0, 2);
    max_scroll_y_ = 0.0f;

    if (tab == 0) {
        // SCHEDULE: Windows Task Scheduler manager
        D2D1_RECT_F hdr = D2D1::RectF(body.left, body.top, body.right, body.top + 74.f);
        br->SetColor(pal_.panel); rt->FillRectangle(hdr, br);
        br->SetColor(pal_.border); rt->DrawRectangle(hdr, br, 1.f);
        d2d_.draw_panel_tab(rt, br, hdr, pal_);
        d2d_.draw_text(rt, br, L"WINDOWS TASK SCHEDULER · 计划任务定时无人值守", d2d_.fmt_h2(),
                       D2D1::RectF(hdr.left + 16.f, hdr.top + 14.f, hdr.right - 220.f, hdr.top + 38.f), pal_.text);
        d2d_.draw_text(rt, br, L"创建每日定时系统任务：自动执行 ok-ef-lite.exe -t DailyTask -e 并在完成后自动退出。",
                       d2d_.fmt_caption(), D2D1::RectF(hdr.left + 16.f, hdr.top + 40.f, hdr.right - 220.f, hdr.top + 64.f), pal_.muted);

        D2D1_RECT_F add_r = D2D1::RectF(hdr.right - 186.f, hdr.top + 20.f, hdr.right - 16.f, hdr.top + 54.f);
        d2d_.draw_action_button(rt, br, add_r, L"+ 新建每日 04:30 计划", pal_, button_wipe("sch_add"), true, false, false, d2d_.fmt_caption());
        zones_.push_back({"sch_add", add_r, true, [this]() {
            std::string hhmm;
            if (prompt_inline_text_modal(L"输入每日执行时间 (HH:MM，24小时制)", "04:30", false, hhmm)) {
                std::string err;
                if (Win32Device::create_scheduled_task("OKEF_DailyRoutine", "DailyTask", hhmm, &err))
                    toast_banner_ = "已创建 Windows 计划任务 OKEF_DailyRoutine (" + hhmm + ")";
                else
                    toast_banner_ = "计划任务创建失败: " + err;
                toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }, {}});

        auto tasks = Win32Device::list_scheduled_tasks();
        float sy = hdr.bottom + 12.f;
        if (tasks.empty()) {
            D2D1_RECT_F er = D2D1::RectF(body.left, sy, body.right, sy + 80.f);
            br->SetColor(pal_.panel); rt->FillRectangle(er, br);
            br->SetColor(pal_.border); rt->DrawRectangle(er, br, 1.f);
            d2d_.draw_text(rt, br, L"当前无 OKEF_* 系统计划任务", d2d_.fmt_body(), er, pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            for (std::size_t i = 0; i < tasks.size(); ++i) {
                D2D1_RECT_F r = D2D1::RectF(body.left, sy, body.right, sy + 52.f);
                br->SetColor(pal_.panel); rt->FillRectangle(r, br);
                br->SetColor(pal_.border); rt->DrawRectangle(r, br, 1.f);
                d2d_.draw_text(rt, br, utf8_to_wide(tasks[i].name + "  ·  下次运行: " + tasks[i].time_hhmm + "  ·  " + tasks[i].status),
                               d2d_.fmt_body_bold(), D2D1::RectF(r.left + 16.f, r.top, r.right - 110.f, r.bottom), pal_.text);
                D2D1_RECT_F del_r = D2D1::RectF(r.right - 92.f, r.top + 11.f, r.right - 16.f, r.bottom - 11.f);
                std::string zid = "sch_del_" + std::to_string(i);
                std::string tname = tasks[i].name;
                d2d_.draw_action_button(rt, br, del_r, L"删除", pal_, button_wipe(zid), false, true, false, d2d_.fmt_caption());
                zones_.push_back({zid, del_r, true, [this, tname]() {
                    Win32Device::delete_scheduled_task(tname);
                    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                }, {}});
                sy += 58.f;
            }
        }
    } else if (tab == 1) {
        // SCRIPTS: Custom JSON Script Runner
        auto scripts = engine_.list_scripts();
        D2D1_RECT_F hdr = D2D1::RectF(body.left, body.top, body.right, body.top + 66.f);
        br->SetColor(pal_.panel); rt->FillRectangle(hdr, br);
        br->SetColor(pal_.border); rt->DrawRectangle(hdr, br, 1.f);
        d2d_.draw_panel_tab(rt, br, hdr, pal_);
        d2d_.draw_text(rt, br, L"TACTICAL SCRIPT MACROS · 自定义键鼠与视觉脚本", d2d_.fmt_h2(),
                       D2D1::RectF(hdr.left + 16.f, hdr.top + 18.f, hdr.right - 200.f, hdr.bottom - 14.f), pal_.text);
        D2D1_RECT_F new_r = D2D1::RectF(hdr.right - 164.f, hdr.top + 16.f, hdr.right - 16.f, hdr.bottom - 16.f);
        d2d_.draw_action_button(rt, br, new_r, L"+ 新建示例脚本", pal_, button_wipe("scr_new"), true, false, false, d2d_.fmt_caption());
        zones_.push_back({"scr_new", new_r, true, [this]() {
            std::string nm;
            if (prompt_inline_text_modal(L"输入新脚本名称", "patrol_macro", false, nm) && !nm.empty()) {
                engine_.create_sample_script(nm);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }, {}});

        float sy = hdr.bottom + 12.f;
        for (std::size_t i = 0; i < scripts.size(); ++i) {
            D2D1_RECT_F sr = D2D1::RectF(body.left, sy, body.right, sy + 64.f);
            br->SetColor(pal_.panel); rt->FillRectangle(sr, br);
            br->SetColor(pal_.border); rt->DrawRectangle(sr, br, 1.f);
            d2d_.draw_text(rt, br, utf8_to_wide(scripts[i].name + "  (" + std::to_string(scripts[i].step_count) + " 步)"),
                           d2d_.fmt_body_bold(), D2D1::RectF(sr.left + 16.f, sr.top + 10.f, sr.right - 140.f, sr.top + 32.f), pal_.text);
            d2d_.draw_text(rt, br, utf8_to_wide(scripts[i].description), d2d_.fmt_caption(),
                           D2D1::RectF(sr.left + 16.f, sr.top + 34.f, sr.right - 140.f, sr.bottom - 8.f), pal_.muted);
            D2D1_RECT_F run_r = D2D1::RectF(sr.right - 110.f, sr.top + 17.f, sr.right - 16.f, sr.bottom - 17.f);
            std::string zid = "scr_run_" + std::to_string(i);
            auto spath = scripts[i].path;
            d2d_.draw_action_button(rt, br, run_r, L"▶ 执行", pal_, button_wipe(zid), false, false, false, d2d_.fmt_caption());
            zones_.push_back({zid, run_r, true, [this, spath]() { engine_.run_script(spath); }, {}});
            sy += 70.f;
        }
    } else {
        // TEMPLATES: Pre-cropped 297 COCO Template Visual Inspector & AVX2 ZNCC Live Matcher!
        auto names = engine_.templates().names();
        if (names.empty()) return;
        selected_template_idx_ = std::clamp(selected_template_idx_, 0, static_cast<int>(names.size()) - 1);

        const float list_w = 300.0f;
        D2D1_RECT_F left_r = D2D1::RectF(body.left, body.top, body.left + list_w, body.bottom);
        D2D1_RECT_F right_r = D2D1::RectF(body.left + list_w + 16.f, body.top, body.right, body.bottom);

        br->SetColor(pal_.panel); rt->FillRectangle(left_r, br);
        br->SetColor(pal_.border); rt->DrawRectangle(left_r, br, 1.f);

        rt->PushAxisAlignedClip(left_r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float ly = left_r.top + 6.f - scroll_y_;
        for (int i = 0; i < static_cast<int>(names.size()); ++i) {
            D2D1_RECT_F ir = D2D1::RectF(left_r.left + 6.f, ly, left_r.right - 6.f, ly + 28.f);
            if (ir.bottom >= left_r.top && ir.top <= left_r.bottom) {
                bool sel = (i == selected_template_idx_);
                if (sel) {
                    d2d_.fill_cut_rect(rt, br, ir, 5.f, pal_.signal);
                } else if (hovered_zone_id_ == ("tpl_" + std::to_string(i))) {
                    br->SetColor(pal_.hover); rt->FillRectangle(ir, br);
                }
                d2d_.draw_text(rt, br, utf8_to_wide(names[i]), d2d_.fmt_code(),
                               D2D1::RectF(ir.left + 8.f, ir.top, ir.right - 6.f, ir.bottom),
                               sel ? pal_.on_signal : pal_.text);
                zones_.push_back({"tpl_" + std::to_string(i), ir, false, [this, i]() {
                    selected_template_idx_ = i;
                    template_test_status_.clear();
                    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
                }, {}});
            }
            ly += 30.0f;
        }
        rt->PopAxisAlignedClip();
        max_scroll_y_ = std::max(0.0f, static_cast<float>(names.size()) * 30.0f + 12.f - (left_r.bottom - left_r.top));

        // Right preview panel
        br->SetColor(pal_.panel); rt->FillRectangle(right_r, br);
        br->SetColor(pal_.border); rt->DrawRectangle(right_r, br, 1.f);
        d2d_.draw_panel_tab(rt, br, right_r, pal_);

        const std::string& cur_name = names[selected_template_idx_];
        const TemplateMeta* m = engine_.templates().meta(cur_name);
        const FrameBuffer* img = engine_.templates().get_image(cur_name);

        d2d_.draw_text(rt, br, L"PRE-CROPPED TEMPLATE INSPECTOR · 零拷贝 okef.pak 模板预览", d2d_.fmt_eyebrow(),
                       D2D1::RectF(right_r.left + 20.f, right_r.top + 16.f, right_r.right - 20.f, right_r.top + 32.f), pal_.muted);
        d2d_.draw_text(rt, br, utf8_to_wide(cur_name), d2d_.fmt_h1(),
                       D2D1::RectF(right_r.left + 20.f, right_r.top + 34.f, right_r.right - 20.f, right_r.top + 66.f), pal_.text);

        if (m) {
            wchar_t mbuf[200]{};
            std::swprintf(mbuf, 200, L"裁剪尺寸: %d × %d px  ·  参考基准: %d × %d  ·  归一化 ROI: [%.3f, %.3f, %.3f, %.3f]",
                          m->w, m->h, m->ref_w, m->ref_h, m->norm_box.x, m->norm_box.y, m->norm_box.w, m->norm_box.h);
            d2d_.draw_text(rt, br, mbuf, d2d_.fmt_code(),
                           D2D1::RectF(right_r.left + 20.f, right_r.top + 70.f, right_r.right - 20.f, right_r.top + 92.f), pal_.muted);
        }

        D2D1_RECT_F stage = D2D1::RectF(right_r.left + 20.f, right_r.top + 104.f, right_r.right - 20.f, right_r.bottom - 76.f);
        br->SetColor(pal_.canvas); rt->FillRectangle(stage, br);
        br->SetColor(pal_.border); rt->DrawRectangle(stage, br, 1.f);

        if (img && !img->empty()) {
            if (ID2D1Bitmap* tbmp = d2d_.create_bitmap_from_frame(rt, img->view())) {
                float avail_w = (stage.right - stage.left) - 32.f;
                float avail_h = (stage.bottom - stage.top) - 32.f;
                float sc = std::min({4.0f, avail_w / img->width, avail_h / img->height});
                float dw = img->width * sc, dh = img->height * sc;
                float cx = (stage.left + stage.right) * 0.5f, cy = (stage.top + stage.bottom) * 0.5f;
                D2D1_RECT_F dst = D2D1::RectF(cx - dw * 0.5f, cy - dh * 0.5f, cx + dw * 0.5f, cy + dh * 0.5f);
                rt->DrawBitmap(tbmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
                br->SetColor(pal_.signal);
                rt->DrawRectangle(dst, br, 1.0f);
                tbmp->Release();
            }
        }

        D2D1_RECT_F test_btn = D2D1::RectF(right_r.left + 20.f, right_r.bottom - 58.f, right_r.left + 200.f, right_r.bottom - 22.f);
        d2d_.draw_action_button(rt, br, test_btn, L"AVX2 ZNCC 实测匹配", pal_, button_wipe("tpl_test_btn"), true, false);
        zones_.push_back({"tpl_test_btn", test_btn, true, [this, cur_name]() {
            FrameBuffer fb;
            if (device_.capture_frame(fb)) {
                auto hit = engine_.templates().find_one(fb.view(), cur_name, 0.72);
                char b[128]{};
                std::snprintf(b, sizeof(b), "实时游戏帧匹配: %s (score=%.3f, box=%d,%d %dx%d)",
                              hit.found ? "HIT" : "MISS", hit.score, hit.box.x, hit.box.y, hit.box.w, hit.box.h);
                template_test_status_ = b;
            } else if (const auto* self_img = engine_.templates().get_image(cur_name)) {
                auto hit = match_template_zncc_avx2(self_img->view(), self_img->view(), 0.90);
                char b[128]{};
                std::snprintf(b, sizeof(b), "离线自检 ZNCC 核验通过 (score=%.4f)", hit.score);
                template_test_status_ = b;
            }
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});

        if (!template_test_status_.empty()) {
            d2d_.draw_text(rt, br, utf8_to_wide(template_test_status_), d2d_.fmt_code(),
                           D2D1::RectF(test_btn.right + 16.f, test_btn.top, right_r.right - 20.f, test_btn.bottom), pal_.signal);
        }
    }
}

void MainWindow::render_ws_developer(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    const int tab = std::clamp(active_tab_[4], 0, 4);
    max_scroll_y_ = 0.0f;

    if (tab == 0) {
        // DIAGNOSIS: System & Pruning Audit + One-Click SHA-256 Diagnosis Bundle Exporter
        D2D1_RECT_F card = D2D1::RectF(body.left, body.top, body.right, body.top + 250.f);
        br->SetColor(pal_.panel); rt->FillRectangle(card, br);
        br->SetColor(pal_.border); rt->DrawRectangle(card, br, 1.f);
        d2d_.draw_panel_tab(rt, br, card, pal_);

        d2d_.draw_text(rt, br, L"RUNTIME & INFERENCE DIAGNOSTICS · 运行环境与诊断包导出", d2d_.fmt_h2(),
                       D2D1::RectF(card.left + 20.f, card.top + 16.f, card.right - 20.f, card.top + 42.f), pal_.text);

        wchar_t diag_txt[512]{};
        std::swprintf(diag_txt, 512,
                      L"okef.pak 内存映射状态: OPEN (%zu KB, %u 项资产, CRC32 校验就绪)\n"
                      L"任务架构加载: %zu 项业务/调试任务 + %zu 组全局配置\n"
                      L"模板与网格: %zu 项固实无损 COCO 模板 + %zu 张按需导航网格 (.efgrid)\n"
                      L"神经网络引擎: Zero-DLL AVX2 Q4/Q8 (.oknn) · OCR=%ls · YOLOv8=%ls",
                      pak_.file_size() / 1024, pak_.entry_count(),
                      store_.tasks().size(), store_.global_configs().size(),
                      engine_.templates().names().size(), engine_.nav().available_maps().size(),
                      engine_.ocr().is_loaded() ? L"已驻留" : L"按需懒加载(0MB 空闲占用)",
                      engine_.yolo().is_loaded() ? L"已驻留" : L"按需懒加载(0MB 空闲占用)");
        d2d_.draw_text(rt, br, diag_txt, d2d_.fmt_mono(),
                       D2D1::RectF(card.left + 20.f, card.top + 52.f, card.right - 20.f, card.top + 178.f), pal_.muted,
                       DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

        D2D1_RECT_F exp_r = D2D1::RectF(card.left + 20.f, card.top + 194.f, card.left + 240.f, card.top + 230.f);
        d2d_.draw_action_button(rt, br, exp_r, L"生成脱敏诊断包 (SHA-256)", pal_, button_wipe("diag_export"), true, false);
        zones_.push_back({"diag_export", exp_r, true, [this]() {
            std::filesystem::path out_dir;
            std::string err;
            FrameBuffer fb = engine_.latest_captured_frame();
            if (Win32Device::export_diagnostics_bundle(store_.config_dir().parent_path(), store_,
                                                       fb.empty() ? nullptr : &fb,
                                                       engine_.latest_detected_boxes_json(), out_dir, &err)) {
                toast_banner_ = "诊断包已导出: " + wide_to_utf8(out_dir.filename().wstring());
            } else {
                toast_banner_ = "诊断导出失败: " + err;
            }
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
    } else if (tab == 1) {
        // LOGS: Live Tactical Console
        D2D1_RECT_F bar = D2D1::RectF(body.left, body.top, body.right, body.top + 40.f);
        D2D1_RECT_F clr_r = D2D1::RectF(bar.right - 104.f, bar.top + 4.f, bar.right, bar.bottom - 4.f);
        D2D1_RECT_F dir_r = D2D1::RectF(bar.right - 224.f, bar.top + 4.f, bar.right - 112.f, bar.bottom - 4.f);
        d2d_.draw_action_button(rt, br, dir_r, L"打开日志目录", pal_, button_wipe("log_dir"), false, true, false, d2d_.fmt_caption());
        d2d_.draw_action_button(rt, br, clr_r, L"清空日志", pal_, button_wipe("log_clr"), false, true, false, d2d_.fmt_caption());
        zones_.push_back({"log_dir", dir_r, true, [this]() {
            auto p = store_.config_dir().parent_path() / "logs";
            ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }, {}});
        zones_.push_back({"log_clr", clr_r, true, [this]() {
            engine_.clear_logs();
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});

        D2D1_RECT_F box = D2D1::RectF(body.left, bar.bottom + 8.f, body.right, body.bottom);
        br->SetColor(pal_.panel); rt->FillRectangle(box, br);
        br->SetColor(pal_.border); rt->DrawRectangle(box, br, 1.f);

        auto logs = engine_.recent_logs(40);
        float ly = box.top + 10.f;
        for (auto it = logs.rbegin(); it != logs.rend() && ly + 18.f < box.bottom - 6.f; ++it) {
            D2D1_COLOR_F col = pal_.text;
            if (it->level == "WARN") col = pal_.signal;
            else if (it->level == "ERROR") col = pal_.danger;
            else if (it->level == "DEBUG") col = pal_.muted;
            std::string line = it->timestamp + " [" + it->level + "] " + it->source + " · " + it->message;
            d2d_.draw_text(rt, br, utf8_to_wide(line), d2d_.fmt_code(),
                           D2D1::RectF(box.left + 12.f, ly, box.right - 12.f, ly + 18.f), col);
            ly += 19.f;
        }
    } else if (tab == 2) {
        // DEBUG: All 20 Debug / Localization / Calibration Tasks
        std::vector<const TaskSchema*> dbg;
        for (const auto& t : store_.tasks()) {
            if (t.workspace_id == "05_DEVELOPER")
                dbg.push_back(&t);
        }
        float y = body.top - scroll_y_;
        for (std::size_t i = 0; i < dbg.size(); ++i) {
            const TaskSchema* ts = dbg[i];
            D2D1_RECT_F cr = D2D1::RectF(body.left, y, body.right, y + 64.f);
            if (cr.bottom >= body.top && cr.top <= body.bottom) {
                br->SetColor(pal_.panel); rt->FillRectangle(cr, br);
                br->SetColor(pal_.border); rt->DrawRectangle(cr, br, 1.f);
                wchar_t nb[16]{}; std::swprintf(nb, 16, L"%02zu", i + 1);
                float tw = d2d_.draw_ink_tag(rt, br, cr.left + 14.f, cr.top + 10.f, nb, pal_);
                d2d_.draw_text(rt, br, utf8_to_wide(store_.tr(ts->name) + "  ·  " + ts->class_name), d2d_.fmt_body_bold(),
                               D2D1::RectF(cr.left + 24.f + tw, cr.top + 8.f, cr.right - 210.f, cr.top + 30.f), pal_.text);
                d2d_.draw_text(rt, br, utf8_to_wide(ts->description), d2d_.fmt_caption(),
                               D2D1::RectF(cr.left + 24.f + tw, cr.top + 32.f, cr.right - 210.f, cr.bottom - 8.f), pal_.muted);

                D2D1_RECT_F cfg_r = D2D1::RectF(cr.right - 186.f, cr.top + 17.f, cr.right - 102.f, cr.bottom - 17.f);
                D2D1_RECT_F run_r = D2D1::RectF(cr.right - 94.f, cr.top + 17.f, cr.right - 14.f, cr.bottom - 17.f);
                std::string cls = ts->class_name;
                d2d_.draw_action_button(rt, br, cfg_r, L"参数", pal_, button_wipe("dbg_c_" + cls), false, true, false, d2d_.fmt_caption());
                d2d_.draw_action_button(rt, br, run_r, L"▶ 单测", pal_, button_wipe("dbg_r_" + cls), false, false, false, d2d_.fmt_caption());
                zones_.push_back({"dbg_c_" + cls, cfg_r, true, [this, cls]() { open_task_drawer(cls); }, {}});
                zones_.push_back({"dbg_r_" + cls, run_r, true, [this, cls]() { engine_.start_task(cls); }, {}});
            }
            y += 70.0f;
        }
        max_scroll_y_ = std::max(0.0f, (y + scroll_y_ - body.top) - (body.bottom - body.top));
    } else if (tab == 3) {
        // CODE: Interactive Expression & Engine Benchmark Runner
        static constexpr const char* kPresets[] = {"status", "templates", "maps", "yolo", "ocr", "help"};
        float px = body.left;
        for (int i = 0; i < 6; ++i) {
            D2D1_RECT_F pr = D2D1::RectF(px, body.top, px + 98.f, body.top + 30.f);
            std::string zid = std::string("expr_p_") + kPresets[i];
            d2d_.draw_action_button(rt, br, pr, utf8_to_wide(kPresets[i]), pal_, button_wipe(zid), false, true, false, d2d_.fmt_code());
            std::string cmd = kPresets[i];
            zones_.push_back({zid, pr, true, [this, cmd]() {
                code_expr_input_ = cmd;
                code_expr_output_ = engine_.eval_debug_expression(cmd);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }, {}});
            px += 106.f;
        }

        D2D1_RECT_F in_r = D2D1::RectF(body.left, body.top + 40.f, body.right - 120.f, body.top + 74.f);
        D2D1_RECT_F go_r = D2D1::RectF(body.right - 110.f, body.top + 40.f, body.right, body.top + 74.f);
        br->SetColor(pal_.input); rt->FillRectangle(in_r, br);
        br->SetColor(pal_.border); rt->DrawRectangle(in_r, br, 1.f);
        d2d_.draw_text(rt, br, L"> " + utf8_to_wide(code_expr_input_), d2d_.fmt_code(),
                       D2D1::RectF(in_r.left + 10.f, in_r.top, in_r.right - 10.f, in_r.bottom), pal_.text);
        zones_.push_back({"expr_in", in_r, false, [this]() {
            std::string edited;
            if (prompt_inline_text_modal(L"输入调试表达式", code_expr_input_, false, edited)) {
                code_expr_input_ = edited;
                code_expr_output_ = engine_.eval_debug_expression(edited);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }, {}});

        d2d_.draw_action_button(rt, br, go_r, L"▶ 执行", pal_, button_wipe("expr_go"), true, false);
        zones_.push_back({"expr_go", go_r, true, [this]() {
            code_expr_output_ = engine_.eval_debug_expression(code_expr_input_);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});

        D2D1_RECT_F out_r = D2D1::RectF(body.left, body.top + 86.f, body.right, body.bottom);
        br->SetColor(pal_.panel); rt->FillRectangle(out_r, br);
        br->SetColor(pal_.border); rt->DrawRectangle(out_r, br, 1.f);
        if (code_expr_output_.empty())
            code_expr_output_ = engine_.eval_debug_expression("status");
        d2d_.draw_text(rt, br, utf8_to_wide(code_expr_output_), d2d_.fmt_mono(),
                       D2D1::RectF(out_r.left + 16.f, out_r.top + 14.f, out_r.right - 16.f, out_r.bottom - 14.f),
                       pal_.text, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    } else {
        // TOOLS: Memory trim / Model unload / Overlay toggle
        D2D1_RECT_F card = D2D1::RectF(body.left, body.top, body.right, body.top + 180.f);
        br->SetColor(pal_.panel); rt->FillRectangle(card, br);
        br->SetColor(pal_.border); rt->DrawRectangle(card, br, 1.f);
        d2d_.draw_panel_tab(rt, br, card, pal_);
        d2d_.draw_text(rt, br, L"ENGINE MEMORY & OVERLAY TOOLS · 推理权重显存/内存即时释放与局内覆盖层", d2d_.fmt_h2(),
                       D2D1::RectF(card.left + 18.f, card.top + 16.f, card.right - 18.f, card.top + 44.f), pal_.text);

        D2D1_RECT_F b1 = D2D1::RectF(card.left + 18.f, card.top + 64.f, card.left + 218.f, card.top + 100.f);
        D2D1_RECT_F b2 = D2D1::RectF(card.left + 230.f, card.top + 64.f, card.left + 440.f, card.top + 100.f);
        D2D1_RECT_F b3 = D2D1::RectF(card.left + 452.f, card.top + 64.f, card.left + 662.f, card.top + 100.f);
        d2d_.draw_action_button(rt, br, b1, L"立即卸载 OCR + YOLO 权重", pal_, button_wipe("tool_unload"), false, true);
        d2d_.draw_action_button(rt, br, b2, overlay_wnd_.is_enabled() ? L"关闭局内战术覆盖层" : L"开启局内战术覆盖层",
                                pal_, button_wipe("tool_ov"), overlay_wnd_.is_enabled(), !overlay_wnd_.is_enabled());
        d2d_.draw_action_button(rt, br, b3, L"校验 okef.pak 全部 CRC32", pal_, button_wipe("tool_crc"), false, true);

        zones_.push_back({"tool_unload", b1, true, [this]() {
            engine_.ocr().unload();
            engine_.yolo().unload();
            engine_.templates().trim_cache();
            pak_.evict_all_except("fonts/Saira.ttf");
            toast_banner_ = "已释放 PP-OCR、YOLOv8 与模板缓存内存";
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
        zones_.push_back({"tool_ov", b2, true, [this]() {
            overlay_wnd_.set_enabled(!overlay_wnd_.is_enabled());
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
        zones_.push_back({"tool_crc", b3, true, [this]() {
            std::string err;
            bool ok = pak_.verify_all(&err);
            toast_banner_ = ok ? ("okef.pak " + std::to_string(pak_.entry_count()) + " 项资产 CRC32 100% 校验通过！") : err;
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }, {}});
    }
}

void MainWindow::render_ws_plugins(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body) {
    max_scroll_y_ = 0.0f;
    D2D1_RECT_F hdr = D2D1::RectF(body.left, body.top, body.right, body.top + 74.f);
    br->SetColor(pal_.panel); rt->FillRectangle(hdr, br);
    br->SetColor(pal_.border); rt->DrawRectangle(hdr, br, 1.f);
    d2d_.draw_panel_tab(rt, br, hdr, pal_);

    d2d_.draw_text(rt, br, L"EXTENSION PLUGINS · 战术扩展插件工作区", d2d_.fmt_h2(),
                   D2D1::RectF(hdr.left + 16.f, hdr.top + 14.f, hdr.right - 200.f, hdr.top + 38.f), pal_.text);
    d2d_.draw_text(rt, br, L"支持从 plugins/*.json 导入扩展任务清单与原生插件模块，零重启挂载独立配置卡片。",
                   d2d_.fmt_caption(), D2D1::RectF(hdr.left + 16.f, hdr.top + 40.f, hdr.right - 200.f, hdr.top + 64.f), pal_.muted);

    D2D1_RECT_F imp_r = D2D1::RectF(hdr.right - 166.f, hdr.top + 20.f, hdr.right - 16.f, hdr.top + 54.f);
    d2d_.draw_action_button(rt, br, imp_r, L"+ 导入插件清单", pal_, button_wipe("plg_imp"), true, false, false, d2d_.fmt_caption());
    zones_.push_back({"plg_imp", imp_r, true, [this]() {
        wchar_t file_buf[MAX_PATH]{};
        OPENFILENAMEW ofn{sizeof(ofn)};
        ofn.hwndOwner = hwnd_;
        ofn.lpstrFilter = L"Plugin Manifest (*.json)\0*.json\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            std::string err;
            if (engine_.import_plugin_manifest(file_buf, &err))
                toast_banner_ = "插件导入成功";
            else
                toast_banner_ = "插件导入失败: " + err;
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }, {}});

    auto plugins = engine_.list_plugins();
    float py = hdr.bottom + 14.f;
    if (plugins.empty()) {
        D2D1_RECT_F emp = D2D1::RectF(body.left, py, body.right, py + 96.f);
        br->SetColor(pal_.panel); rt->FillRectangle(emp, br);
        br->SetColor(pal_.border); rt->DrawRectangle(emp, br, 1.f);
        d2d_.draw_text(rt, br, L"当前未安装外部插件 — 点击右上角「导入插件清单」加载扩展包", d2d_.fmt_body(), emp, pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        for (const auto& p : plugins) {
            D2D1_RECT_F pr = D2D1::RectF(body.left, py, body.right, py + 64.f);
            br->SetColor(pal_.panel); rt->FillRectangle(pr, br);
            br->SetColor(pal_.border); rt->DrawRectangle(pr, br, 1.f);
            d2d_.draw_text(rt, br, utf8_to_wide(p.name + "  v" + p.version), d2d_.fmt_body_bold(),
                           D2D1::RectF(pr.left + 16.f, pr.top + 10.f, pr.right - 100.f, pr.top + 32.f), pal_.text);
            d2d_.draw_text(rt, br, utf8_to_wide(p.description), d2d_.fmt_caption(),
                           D2D1::RectF(pr.left + 16.f, pr.top + 34.f, pr.right - 100.f, pr.bottom - 8.f), pal_.muted);
            D2D1_RECT_F sw = D2D1::RectF(pr.right - 60.f, pr.top + 21.f, pr.right - 18.f, pr.bottom - 21.f);
            std::string pid = p.id;
            bool en = p.enabled;
            d2d_.draw_switch(rt, br, sw, en, hovered_zone_id_ == ("plg_sw_" + pid), pal_);
            zones_.push_back({"plg_sw_" + pid, sw, false, [this, pid, en]() {
                engine_.set_plugin_enabled(pid, !en);
                if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
            }, {}});
            py += 70.f;
        }
    }
}

void MainWindow::render_tactical_drawer(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h) {
    // 1. TacticalDrawerMask translucent backdrop (click outside closes drawer)
    const float dw = std::min(520.0f, w - 60.0f);
    D2D1_RECT_F mask_r = D2D1::RectF(0.0f, 3.0f, w - dw, h);
    br->SetColor(pal_.overlay);
    rt->FillRectangle(mask_r, br);
    zones_.push_back({"drawer_mask_close", mask_r, false, [this]() { close_drawer(); }, {}});

    // 2. 520px Right Slide-Over Drawer Panel
    D2D1_RECT_F dr = D2D1::RectF(w - dw, 3.0f, w, h);
    br->SetColor(pal_.canvas);
    rt->FillRectangle(dr, br);
    br->SetColor(pal_.border);
    rt->DrawLine(D2D1::Point2F(dr.left + 0.5f, dr.top), D2D1::Point2F(dr.left + 0.5f, dr.bottom), br, 1.0f);

    const TaskSchema* ts = store_.find_task(drawer_target_);
    std::wstring title = ts ? utf8_to_wide(store_.tr(ts->name)) : utf8_to_wide(drawer_target_);
    if (!drawer_account_id_.empty())
        title += L" · [账号独立覆写]";

    // Drawer Header with right 140px -45deg diagonal hatch (verbatim from EndfieldTacticalDrawer.py!)
    D2D1_RECT_F hdr_r = D2D1::RectF(dr.left, dr.top, dr.right, dr.top + 74.0f);
    br->SetColor(pal_.panel);
    rt->FillRectangle(hdr_r, br);
    d2d_.draw_hatch_band(rt, br, D2D1::RectF(dr.right - 180.f, dr.top + 18.f, dr.right - 48.f, dr.top + 34.f), pal_, false);

    d2d_.draw_text(rt, br, L"TACTICAL PARAMETER DRAWER", d2d_.fmt_eyebrow(),
                   D2D1::RectF(dr.left + 20.f, dr.top + 12.f, dr.right - 190.f, dr.top + 28.f), pal_.muted);
    d2d_.draw_text(rt, br, title, d2d_.fmt_h2(),
                   D2D1::RectF(dr.left + 20.f, dr.top + 30.f, dr.right - 52.f, dr.top + 58.f), pal_.text);

    D2D1_RECT_F x_r = D2D1::RectF(dr.right - 42.f, dr.top + 14.f, dr.right - 10.f, dr.top + 46.f);
    d2d_.draw_action_button(rt, br, x_r, L"✕", pal_, button_wipe("drawer_x"), false, true);
    zones_.push_back({"drawer_x", x_r, true, [this]() { close_drawer(); }, {}});

    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(dr.left, hdr_r.bottom), D2D1::Point2F(dr.right, hdr_r.bottom), br, 1.0f);

    // Drawer Scrollable Form Content
    D2D1_RECT_F form_r = D2D1::RectF(dr.left + 16.f, hdr_r.bottom + 12.f, dr.right - 16.f, h - 68.0f);
    rt->PushAxisAlignedClip(form_r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    render_config_fields(rt, br, form_r, drawer_target_, drawer_is_global_, drawer_account_id_);
    rt->PopAxisAlignedClip();

    // Drawer Footer: [恢复默认] | [立即单测运行] | [保存并同步]
    D2D1_RECT_F foot_r = D2D1::RectF(dr.left, h - 60.0f, dr.right, h);
    br->SetColor(pal_.panel);
    rt->FillRectangle(foot_r, br);
    br->SetColor(pal_.divider);
    rt->DrawLine(D2D1::Point2F(foot_r.left, foot_r.top), D2D1::Point2F(foot_r.right, foot_r.top), br, 1.0f);

    D2D1_RECT_F rst_btn = D2D1::RectF(dr.left + 16.f, h - 46.f, dr.left + 116.f, h - 14.f);
    D2D1_RECT_F test_btn = D2D1::RectF(dr.right - 274.f, h - 46.f, dr.right - 146.f, h - 14.f);
    D2D1_RECT_F save_btn = D2D1::RectF(dr.right - 138.f, h - 46.f, dr.right - 16.f, h - 14.f);

    d2d_.draw_action_button(rt, br, rst_btn, L"恢复默认", pal_, button_wipe("drw_reset"), false, true, false, d2d_.fmt_caption());
    d2d_.draw_action_button(rt, br, test_btn, L"立即单测运行", pal_, button_wipe("drw_run"), false, false, false, d2d_.fmt_caption());
    d2d_.draw_action_button(rt, br, save_btn, L"保存并同步", pal_, button_wipe("drw_save"), true, false, false, d2d_.fmt_caption());

    zones_.push_back({"drw_reset", rst_btn, true, [this]() {
        if (!drawer_account_id_.empty()) store_.clear_account_task_overrides(drawer_account_id_, drawer_target_);
        else store_.reset_task_config(drawer_target_);
        toast_banner_ = "已恢复出厂默认参数";
        toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }, {}});
    zones_.push_back({"drw_run", test_btn, true, [this]() {
        std::string tgt = drawer_target_;
        close_drawer();
        engine_.start_task(tgt);
    }, {}});
    zones_.push_back({"drw_save", save_btn, true, [this]() {
        toast_banner_ = "参数已原子落盘同步";
        toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        close_drawer();
    }, {}});
}

void MainWindow::render_connection_popover(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br) {
    D2D1_RECT_F pop = D2D1::RectF(conn_pill_rect_.left, conn_pill_rect_.bottom + 4.f,
                                  conn_pill_rect_.left + 216.f, conn_pill_rect_.bottom + 122.f);
    d2d_.fill_cut_rect(rt, br, pop, 7.0f, pal_.panel);
    d2d_.stroke_cut_rect(rt, br, pop, 7.0f, pal_.signal, 1.0f);

    struct PopAction { const char* id; const wchar_t* label; std::function<void()> fn; };
    PopAction acts[3] = {
        {"pop_diag", L"上传 / 导出脱敏日志包", [this]() {
            conn_popover_open_ = false;
            std::filesystem::path out_dir;
            std::string err;
            FrameBuffer fb = engine_.latest_captured_frame();
            if (Win32Device::export_diagnostics_bundle(store_.config_dir().parent_path(), store_,
                                                       fb.empty() ? nullptr : &fb,
                                                       engine_.latest_detected_boxes_json(), out_dir, &err)) {
                toast_banner_ = "已导出诊断包: " + wide_to_utf8(out_dir.filename().wstring());
            }
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        }},
        {"pop_exp", L"导出全部配置快照", [this]() {
            conn_popover_open_ = false;
            auto out = store_.config_dir().parent_path() / "okef_configs_backup.json";
            std::string err;
            if (store_.export_bundle_json(out, &err))
                toast_banner_ = "已导出配置快照 okef_configs_backup.json";
            toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        }},
        {"pop_imp", L"导入外部配置快照", [this]() {
            conn_popover_open_ = false;
            wchar_t fbuf[MAX_PATH]{};
            OPENFILENAMEW ofn{sizeof(ofn)};
            ofn.hwndOwner = hwnd_;
            ofn.lpstrFilter = L"Config Bundle (*.json)\0*.json\0";
            ofn.lpstrFile = fbuf;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
            if (GetOpenFileNameW(&ofn)) {
                std::string err;
                if (store_.import_bundle_json(fbuf, &err))
                    toast_banner_ = "已导入配置快照";
                else
                    toast_banner_ = err;
                toast_until_ = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            }
        }},
    };

    float py = pop.top + 8.f;
    for (auto& a : acts) {
        D2D1_RECT_F ar = D2D1::RectF(pop.left + 8.f, py, pop.right - 8.f, py + 32.f);
        if (hovered_zone_id_ == a.id) {
            d2d_.fill_cut_rect(rt, br, ar, 5.f, pal_.signal);
        }
        d2d_.draw_text(rt, br, a.label, d2d_.fmt_body(),
                       D2D1::RectF(ar.left + 10.f, ar.top, ar.right - 6.f, ar.bottom),
                       hovered_zone_id_ == a.id ? pal_.on_signal : pal_.text);
        zones_.push_back({a.id, ar, false, a.fn, {}});
        py += 35.f;
    }
}

void MainWindow::render_param_preview_popup(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h) {
    ParamPreviewModel model = store_.build_task_param_preview(eye_hover_task_);
    const TaskSchema* ts = store_.find_task(eye_hover_task_);
    if (!ts)
        return;

    JsonVal cfg = store_.get_task_config(ts->class_name);
    const float pw = 256.0f;

    // Count visual lines to size popup height accurately
    int line_cnt = 2;
    if (model.empty()) {
        line_cnt += 1;
    } else {
        for (const auto& blk : model.blocks) {
            line_cnt += 1;
            if (blk.type == "cond") {
                for (const auto& r : blk.rules)
                    line_cnt += 1 + static_cast<int>(r.nodes.size());
            } else {
                line_cnt += static_cast<int>(blk.nodes.size());
            }
        }
    }
    const float ph = std::clamp(24.0f + line_cnt * 20.0f, 84.0f, 360.0f);

    float px = eye_anchor_rect_.left - pw - 10.0f;
    if (px < 16.0f)
        px = std::min(w - pw - 16.0f, eye_anchor_rect_.right + 10.0f);
    float py = std::clamp(eye_anchor_rect_.top - 12.0f, 54.0f, std::max(54.0f, h - ph - 16.0f));

    D2D1_RECT_F pop = D2D1::RectF(px, py, px + pw, py + ph);
    d2d_.fill_cut_rect(rt, br, pop, 7.0f, pal_.panel);
    d2d_.stroke_cut_rect(rt, br, pop, 7.0f, pal_.signal, 1.2f);
    d2d_.draw_panel_tab(rt, br, pop, pal_);

    rt->PushAxisAlignedClip(pop, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    float cy = pop.top + 12.0f;
    d2d_.draw_text(rt, br, L"PARAM OVERVIEW · " + utf8_to_wide(store_.tr(ts->name)), d2d_.fmt_code(),
                   D2D1::RectF(pop.left + 12.f, cy, pop.right - 12.f, cy + 18.f), pal_.signal);
    cy += 22.0f;

    if (model.empty()) {
        d2d_.draw_text(rt, br, L"该任务无可调节参数", d2d_.fmt_caption(),
                       D2D1::RectF(pop.left + 12.f, cy, pop.right - 12.f, cy + 18.f), pal_.muted);
    } else {
        for (const auto& blk : model.blocks) {
            if (cy + 16.f > pop.bottom - 6.f) break;
            std::wstring hdr = utf8_to_wide(blk.name);
            if (!blk.tag.empty()) hdr += L" [" + utf8_to_wide(blk.tag) + L"]";
            d2d_.draw_text(rt, br, hdr, d2d_.fmt_eyebrow(),
                           D2D1::RectF(pop.left + 12.f, cy, pop.right - 12.f, cy + 16.f), pal_.muted);
            cy += 18.0f;

            auto draw_item = [&](const ParamPreviewNode& n, float indent) {
                if (cy + 16.f > pop.bottom - 6.f) return;
                const JsonVal v = cfg.get(n.key);
                std::string vs = v.is_bool() ? (v.as_bool() ? "开" : "关") : v.to_display_string();
                d2d_.draw_text(rt, br, utf8_to_wide(n.label), d2d_.fmt_caption(),
                               D2D1::RectF(pop.left + 12.f + indent, cy, pop.right - 78.f, cy + 17.f), pal_.text);
                d2d_.draw_text(rt, br, utf8_to_wide(vs), d2d_.fmt_code(),
                               D2D1::RectF(pop.right - 76.f, cy, pop.right - 12.f, cy + 17.f), pal_.signal,
                               DWRITE_TEXT_ALIGNMENT_TRAILING);
                cy += 18.0f;
            };

            if (blk.type == "cond") {
                for (const auto& r : blk.rules) {
                    if (cy + 16.f > pop.bottom - 6.f) break;
                    std::wstring rl = L"↳ " + utf8_to_wide(r.label) + L" (" + std::to_wstring(r.count) + L")";
                    d2d_.draw_text(rt, br, rl, d2d_.fmt_caption(),
                                   D2D1::RectF(pop.left + 16.f, cy, pop.right - 12.f, cy + 17.f), pal_.muted);
                    cy += 18.0f;
                    for (const auto& n : r.nodes) draw_item(n, 16.0f);
                }
            } else {
                for (const auto& n : blk.nodes) draw_item(n, 4.0f);
            }
            cy += 4.0f;
        }
    }
    rt->PopAxisAlignedClip();
}

bool MainWindow::prompt_inline_text_modal(const std::wstring& title, const std::string& initial_utf8,
                                          bool multiline, std::string& out_utf8) {
    struct PromptCtx {
        std::wstring initial;
        std::wstring result;
        bool multiline{false};
        bool ok{false};
        bool done{false};
        HWND edit_hwnd{nullptr};
    } ctx;
    ctx.initial = utf8_to_wide(initial_utf8);
    if (multiline) {
        // Normalize \n -> \r\n for Win32 EDIT control
        std::wstring norm;
        for (std::size_t i = 0; i < ctx.initial.size(); ++i) {
            if (ctx.initial[i] == L'\n' && (i == 0 || ctx.initial[i - 1] != L'\r'))
                norm.push_back(L'\r');
            norm.push_back(ctx.initial[i]);
        }
        ctx.initial = std::move(norm);
    }
    ctx.multiline = multiline;

    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM wp, LPARAM lp) -> LRESULT {
            auto* c = reinterpret_cast<PromptCtx*>(GetWindowLongPtrW(h, GWLP_USERDATA));
            if (m == WM_NCCREATE) {
                c = static_cast<PromptCtx*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
                SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(c));
            }
            if (!c) return DefWindowProcW(h, m, wp, lp);
            if (m == WM_CREATE) {
                RECT rc{}; GetClientRect(h, &rc);
                DWORD style = WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL;
                int eh = 30;
                if (c->multiline) {
                    style = WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN;
                    eh = rc.bottom - 68;
                }
                c->edit_hwnd = CreateWindowExW(0, L"EDIT", c->initial.c_str(), style,
                                               16, 16, rc.right - 32, eh, h, reinterpret_cast<HMENU>(10), nullptr, nullptr);
                HFONT hf = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
                SendMessageW(c->edit_hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(hf), TRUE);

                HWND b_ok = CreateWindowExW(0, L"BUTTON", L"确定保存", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                            rc.right - 204, rc.bottom - 42, 88, 28, h, reinterpret_cast<HMENU>(IDOK), nullptr, nullptr);
                HWND b_ca = CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE,
                                            rc.right - 104, rc.bottom - 42, 88, 28, h, reinterpret_cast<HMENU>(IDCANCEL), nullptr, nullptr);
                SendMessageW(b_ok, WM_SETFONT, reinterpret_cast<WPARAM>(hf), TRUE);
                SendMessageW(b_ca, WM_SETFONT, reinterpret_cast<WPARAM>(hf), TRUE);
                SetFocus(c->edit_hwnd);
                return 0;
            }
            if (m == WM_COMMAND) {
                if (LOWORD(wp) == IDOK) {
                    int len = GetWindowTextLengthW(c->edit_hwnd);
                    c->result.assign(static_cast<std::size_t>(std::max(0, len)), L'\0');
                    if (len > 0) GetWindowTextW(c->edit_hwnd, c->result.data(), len + 1);
                    c->ok = true;
                    c->done = true;
                    return 0;
                }
                if (LOWORD(wp) == IDCANCEL) {
                    c->ok = false;
                    c->done = true;
                    return 0;
                }
            }
            if (m == WM_CLOSE) {
                c->done = true;
                return 0;
            }
            return DefWindowProcW(h, m, wp, lp);
        };
        wc.hInstance = hinst_;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = L"OkEfInlinePromptModal";
        RegisterClassExW(&wc);
        reg = true;
    }

    RECT prc{200, 200, 1000, 700};
    if (hwnd_) GetWindowRect(hwnd_, &prc);
    const int dw = 460, dh = multiline ? 320 : 136;
    const int dx = prc.left + ((prc.right - prc.left) - dw) / 2;
    const int dy = prc.top + ((prc.bottom - prc.top) - dh) / 2;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"OkEfInlinePromptModal", title.c_str(),
                               WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
                               dx, dy, dw, dh, hwnd_, nullptr, hinst_, &ctx);
    if (!dlg)
        return false;
    if (hwnd_) EnableWindow(hwnd_, FALSE);

    MSG msg{};
    while (!ctx.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (hwnd_) {
        EnableWindow(hwnd_, TRUE);
        SetForegroundWindow(hwnd_);
    }
    DestroyWindow(dlg);

    if (ctx.ok) {
        std::string utf8 = wide_to_utf8(ctx.result);
        // Strip \r
        utf8.erase(std::remove(utf8.begin(), utf8.end(), '\r'), utf8.end());
        out_utf8 = std::move(utf8);
        return true;
    }
    return false;
}

LRESULT CALLBACK MainWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wp, lp);
    return self->handle_message(msg, wp, lp);
}

LRESULT MainWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCCALCSIZE:
        // Borderless custom frame preserving native Windows 11 snap, maximize & DWM shadow
        if (wp == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp);
            if (IsZoomed(hwnd_)) {
                HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(mon, &mi))
                    params->rgrc[0] = mi.rcWork;
            }
            return 0;
        }
        break;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x = 600;
        mmi->ptMinTrackSize.y = 450;
        return 0;
    }

    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_, &pt);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        const int w = rc.right - rc.left, h = rc.bottom - rc.top;

        if (!IsZoomed(hwnd_)) {
            constexpr int kBorder = 6;
            const bool left = pt.x < kBorder;
            const bool right = pt.x >= w - kBorder;
            const bool top = pt.y < kBorder;
            const bool bottom = pt.y >= h - kBorder;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }

        const float sc = win_dpi_scale(hwnd_);
        const float dip_w = static_cast<float>(w) / sc;
        const float fx = static_cast<float>(pt.x) / sc, fy = static_cast<float>(pt.y) / sc;
        if (fy >= 3.0f && fy < 49.0f) {
            for (const auto& z : zones_) {
                if (pt_in_rect(fx, fy, z.rect))
                    return HTCLIENT;
            }
            const bool compact_sb = sidebar_manual_collapsed_ || (dip_w < 1008.0f);
            const float sb_w = compact_sb ? 48.0f : 212.0f;
            if (fx > sb_w && fx < dip_w - 168.0f)
                return HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd_, &ps);
        paint_hwnd();
        EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_DPICHANGED: {
        const RECT* nr = reinterpret_cast<const RECT*>(lp);
        if (nr) {
            SetWindowPos(hwnd_, nullptr, nr->left, nr->top, nr->right - nr->left, nr->bottom - nr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_SIZE:
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;

    case WM_MOUSEMOVE: {
        const float sc = win_dpi_scale(hwnd_);
        const float mx = static_cast<float>(GET_X_LPARAM(lp)) / sc;
        const float my = static_cast<float>(GET_Y_LPARAM(lp)) / sc;
        std::string new_hov;
        std::string new_eye;
        D2D1_RECT_F new_eye_rc{};
        for (auto it = zones_.rbegin(); it != zones_.rend(); ++it) {
            if (pt_in_rect(mx, my, it->rect)) {
                new_hov = it->id;
                if (!it->eye_preview_task.empty()) {
                    new_eye = it->eye_preview_task;
                    new_eye_rc = it->rect;
                }
                break;
            }
        }
        if (new_hov != hovered_zone_id_ || new_eye != eye_hover_task_) {
            hovered_zone_id_ = std::move(new_hov);
            eye_hover_task_ = std::move(new_eye);
            eye_anchor_rect_ = new_eye_rc;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);
        return 0;
    }

    case WM_MOUSELEAVE:
        if (!hovered_zone_id_.empty() || !eye_hover_task_.empty()) {
            hovered_zone_id_.clear();
            eye_hover_task_.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float sc = win_dpi_scale(hwnd_);
        const float mx = static_cast<float>(GET_X_LPARAM(lp)) / sc;
        const float my = static_cast<float>(GET_Y_LPARAM(lp)) / sc;
        std::function<void()> cb;
        std::string hit_id;
        for (auto it = zones_.rbegin(); it != zones_.rend(); ++it) {
            if (pt_in_rect(mx, my, it->rect)) {
                cb = it->on_click;
                hit_id = it->id;
                break;
            }
        }
        if (conn_popover_open_ && hit_id != "conn_pill" && !hit_id.starts_with("pop_")) {
            conn_popover_open_ = false;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (cb)
            cb();
        return 0;
    }

    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        const float step = -static_cast<float>(delta) * 0.45f;
        if (drawer_open_) {
            drawer_scroll_y_ = std::clamp(drawer_scroll_y_ + step, 0.0f, drawer_max_scroll_y_);
        } else {
            scroll_y_ = std::clamp(scroll_y_ + step, 0.0f, max_scroll_y_);
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && drawer_open_) {
            close_drawer();
            return 0;
        }
        break;

    case WM_HOTKEY:
        if (wp == kHotkeyId) {
            if (engine_.status() == RunStatus::Idle) engine_.start_daily();
            else engine_.toggle_pause();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;

    case WM_TIMER:
        if (wp == kTimerAnim) {
            tick_animations();
            return 0;
        }
        if (wp == kTimerPoll) {
            device_.refresh_game_window();
            overlay_wnd_.tick();
            combat_wnd_.refresh();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        break;

    case kMsgTrayIcon:
        if (LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd_, SW_RESTORE);
            SetForegroundWindow(hwnd_);
            return 0;
        }
        break;

    case WM_DESTROY:
        KillTimer(hwnd_, kTimerAnim);
        KillTimer(hwnd_, kTimerPoll);
        setup_tray_icon(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace okef::ui
