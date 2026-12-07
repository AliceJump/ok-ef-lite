#pragma once

#include "../core/config_store.h"
#include "../core/pak_archive.h"
#include "../platform/win32_device.h"
#include "../runtime/task_engine.h"
#include "aux_windows.h"
#include "d2d_context.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace okef::ui {

class MainWindow {
public:
    MainWindow(const PakArchive& pak, AppConfigStore& store, Win32Device& device, TaskEngine& engine);
    ~MainWindow();

    bool create_and_show(HINSTANCE hinst, int cmd_show = SW_SHOW);
    int run_message_loop();

    // Headless WIC Direct2D render verification (--render-preview <dir>)
    bool render_headless_previews(const std::filesystem::path& out_dir);

    // Programmatic UI navigation for live desktop verification
    void switch_workspace(int ws_index, int tab_index = 0);
    void set_dark_theme(bool is_dark);
    void open_task_drawer(std::string_view task_class);
    void close_drawer();

    HWND hwnd() const noexcept { return hwnd_; }

private:
    struct InteractiveZone {
        std::string id;
        D2D1_RECT_F rect{};
        bool is_action_btn{false};
        std::function<void()> on_click;
        std::string eye_preview_task; // non-empty => hovering triggers ParamPreviewPopup!
    };

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    void rebuild_hotkey();
    void setup_tray_icon(bool add);
    void tick_animations();
    float button_wipe(const std::string& id) const;

    void paint_hwnd();
    void render_scene(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h);

    // Sub-renderers matching Endfield GUI components 1:1
    void render_sidebar(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float sb_w, float h);
    void render_top_runbar(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x0, float w, float bar_h);
    void render_workspace(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& area);

    void render_ws_system(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);
    void render_ws_daily(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);
    void render_ws_operations(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);
    void render_ws_automation(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);
    void render_ws_developer(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);
    void render_ws_plugins(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& body);

    void render_config_fields(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& area,
                              const std::string& owner_id, bool is_global, const std::string& account_override_id = {});
    void render_tactical_drawer(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h);
    void render_connection_popover(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br);
    void render_param_preview_popup(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float w, float h);

    bool prompt_inline_text_modal(const std::wstring& title, const std::string& initial_utf8,
                                  bool multiline, std::string& out_utf8);

    const PakArchive& pak_;
    AppConfigStore& store_;
    Win32Device& device_;
    TaskEngine& engine_;

    HINSTANCE hinst_{nullptr};
    HWND hwnd_{nullptr};
    D2DResources d2d_;
    ID2D1HwndRenderTarget* rt_{nullptr};
    ID2D1SolidColorBrush* brush_{nullptr};
    EndfieldPalette pal_{EndfieldPalette::dark()};

    InGameOverlayWindow overlay_wnd_;
    CombatDecisionWindow combat_wnd_;

    // Shell navigation state (01..06 Workspaces, default = 1 -> 02 · DAILY)
    int active_ws_{1};
    int active_tab_[6]{0, 0, 0, 0, 0, 0};
    bool sidebar_manual_collapsed_{false};
    float scroll_y_{0.0f};
    float max_scroll_y_{0.0f};
    float drawer_scroll_y_{0.0f};
    float drawer_max_scroll_y_{0.0f};

    // Tactical Drawer (520px right slide-over)
    bool drawer_open_{false};
    bool drawer_is_global_{false};
    std::string drawer_target_; // Task class_name or GlobalConfig name
    std::string drawer_account_id_; // Non-empty when editing per-account task overrides

    // Popovers & Hover Preview
    bool conn_popover_open_{false};
    D2D1_RECT_F conn_pill_rect_{};
    std::string hovered_zone_id_;
    std::string eye_hover_task_;
    D2D1_RECT_F eye_anchor_rect_{};

    // Sub-tab state
    int selected_global_cfg_idx_{0};
    int selected_account_idx_{0};
    int selected_account_task_idx_{0};
    int selected_template_idx_{0};
    std::string template_test_status_;
    std::string code_expr_input_{"status"};
    std::string code_expr_output_;
    std::string toast_banner_;
    std::chrono::steady_clock::time_point toast_until_{};

    // Smooth 280ms EndfieldActionButton wipe animations & Running pulse
    std::unordered_map<std::string, float> btn_wipe_;
    std::chrono::steady_clock::time_point last_anim_tick_{};
    float pulse_phase_{0.0f};
    int registered_hotkey_vk_{VK_F9};

    std::vector<InteractiveZone> zones_;
};

} // namespace okef::ui
