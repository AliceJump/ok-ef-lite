#pragma once

#include "../core/config_store.h"
#include "../core/rotation_ast.h"
#include "../platform/win32_device.h"
#include "../runtime/task_engine.h"
#include "d2d_context.h"

#include <functional>
#include <string>
#include <vector>

namespace okef::ui {

// 1. Topmost click-through tactical in-game overlay (detection boxes, heading arrow, bottom-left UID mask)
class InGameOverlayWindow {
public:
    InGameOverlayWindow(Win32Device& device, TaskEngine& engine);
    ~InGameOverlayWindow();

    bool create(HINSTANCE hinst);
    void set_enabled(bool enabled);
    bool is_enabled() const noexcept { return enabled_; }
    void tick();
    void destroy();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void paint_gdi(HDC hdc, int w, int h);

    Win32Device& device_;
    TaskEngine& engine_;
    HWND hwnd_{nullptr};
    bool enabled_{false};
};

// 2. Floating Endfield Tactical CombatDecisionWindow (live skill gauge, link pulse, ult slots, decision timeline)
class CombatDecisionWindow {
public:
    CombatDecisionWindow(D2DResources& d2d, TaskEngine& engine);
    ~CombatDecisionWindow();

    bool show(HINSTANCE hinst, bool is_dark);
    void hide();
    bool is_visible() const noexcept;
    void set_dark_theme(bool is_dark);
    void refresh();
    void destroy();

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void render();

    D2DResources& d2d_;
    TaskEngine& engine_;
    HWND hwnd_{nullptr};
    ID2D1HwndRenderTarget* rt_{nullptr};
    ID2D1SolidColorBrush* brush_{nullptr};
    EndfieldPalette pal_{EndfieldPalette::dark()};
};

// 3. Modal ConditionalRotationPanel AST Visual Editor (_ConditionListEditDialog + _ConditionEditDialog)
class RotationAstModal {
public:
    static bool edit_modal(HINSTANCE hinst, HWND parent, D2DResources& d2d, bool is_dark,
                           const JsonVal& initial_ast, JsonVal& out_ast);
};

} // namespace okef::ui
