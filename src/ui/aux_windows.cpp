#include "aux_windows.h"

#include <windowsx.h>
#include <cmath>
#include <cstdio>

namespace okef::ui {

// ============================================================================
// 1. InGameOverlayWindow (Topmost Click-Through Layered ColorKey Overlay)
// ============================================================================
InGameOverlayWindow::InGameOverlayWindow(Win32Device& device, TaskEngine& engine)
    : device_(device), engine_(engine) {}

InGameOverlayWindow::~InGameOverlayWindow() {
    destroy();
}

bool InGameOverlayWindow::create(HINSTANCE hinst) {
    if (hwnd_)
        return true;
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = hinst;
        wc.lpszClassName = L"OkEfTacticalOverlayWnd";
        wc.hbrBackground = nullptr;
        RegisterClassExW(&wc);
        reg = true;
    }
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"OkEfTacticalOverlayWnd", L"OKEF Overlay", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, hinst, this);
    if (!hwnd_)
        return false;
    SetLayeredWindowAttributes(hwnd_, RGB(1, 1, 1), 255, LWA_COLORKEY);
    return true;
}

void InGameOverlayWindow::set_enabled(bool enabled) {
    enabled_ = enabled;
    if (hwnd_ && !enabled_)
        ShowWindow(hwnd_, SW_HIDE);
}

void InGameOverlayWindow::destroy() {
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void InGameOverlayWindow::tick() {
    if (!hwnd_ || !enabled_)
        return;
    GameWindowInfo gw = device_.current_window();
    if (!gw.connected() || gw.is_minimized) {
        if (IsWindowVisible(hwnd_))
            ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    POINT tl{0, 0};
    ClientToScreen(gw.hwnd, &tl);
    SetWindowPos(hwnd_, HWND_TOPMOST, tl.x, tl.y, gw.client_w, gw.client_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void InGameOverlayWindow::paint_gdi(HDC hdc, int w, int h) {
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    HBRUSH clear_br = CreateSolidBrush(RGB(1, 1, 1));
    RECT full{0, 0, w, h};
    FillRect(mem, &full, clear_br);
    DeleteObject(clear_br);

    HBRUSH uid_br = CreateSolidBrush(RGB(22, 22, 22));
    RECT uid_rc{0, static_cast<LONG>(h * 0.945), static_cast<LONG>(w * 0.165), h};
    FillRect(mem, &uid_rc, uid_br);
    DeleteObject(uid_br);

    SetBkMode(mem, OPAQUE);
    SetBkColor(mem, RGB(22, 22, 22));
    SetTextColor(mem, RGB(255, 250, 0));
    const wchar_t* uid_tag = L" OK-EF · UID SHIELD ";
    TextOutW(mem, 8, uid_rc.top + 4, uid_tag, static_cast<int>(std::wcslen(uid_tag)));

    OverlayFrameState ov = engine_.latest_overlay_state();
    if (ov.active) {
        HPEN pen_ylw = CreatePen(PS_SOLID, 2, RGB(255, 250, 0));
        HGDIOBJ old_pen = SelectObject(mem, pen_ylw);
        HGDIOBJ old_br = SelectObject(mem, GetStockObject(NULL_BRUSH));

        for (const auto& b : ov.boxes) {
            Rectangle(mem, b.rect.x, b.rect.y, b.rect.right(), b.rect.bottom());
            std::wstring lbl = utf8_to_wide(b.label);
            TextOutW(mem, b.rect.x, std::max(0, b.rect.y - 18), lbl.c_str(), static_cast<int>(lbl.size()));
        }

        if (ov.has_arrow) {
            int cx = w / 2, cy = h / 2;
            double rad = (ov.arrow_angle_deg - 90.0) * 3.14159265358979323846 / 180.0;
            int tx = cx + static_cast<int>(std::cos(rad) * 72.0);
            int ty = cy + static_cast<int>(std::sin(rad) * 72.0);
            MoveToEx(mem, cx, cy, nullptr);
            LineTo(mem, tx, ty);
            Ellipse(mem, tx - 5, ty - 5, tx + 5, ty + 5);
        }

        SelectObject(mem, old_br);
        SelectObject(mem, old_pen);
        DeleteObject(pen_ylw);
    }

    BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK InGameOverlayWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<InGameOverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<InGameOverlayWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self && msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        self->paint_gdi(hdc, rc.right - rc.left, rc.bottom - rc.top);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// 2. CombatDecisionWindow (Floating Endfield Tactical HUD)
// ============================================================================
CombatDecisionWindow::CombatDecisionWindow(D2DResources& d2d, TaskEngine& engine)
    : d2d_(d2d), engine_(engine) {}

CombatDecisionWindow::~CombatDecisionWindow() {
    destroy();
}

void CombatDecisionWindow::destroy() {
    if (brush_) { brush_->Release(); brush_ = nullptr; }
    if (rt_) { rt_->Release(); rt_ = nullptr; }
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
}

bool CombatDecisionWindow::is_visible() const noexcept {
    return hwnd_ && IsWindowVisible(hwnd_);
}

void CombatDecisionWindow::set_dark_theme(bool is_dark) {
    pal_ = is_dark ? EndfieldPalette::dark() : EndfieldPalette::light();
    refresh();
}

void CombatDecisionWindow::hide() {
    if (hwnd_)
        ShowWindow(hwnd_, SW_HIDE);
}

bool CombatDecisionWindow::show(HINSTANCE hinst, bool is_dark) {
    pal_ = is_dark ? EndfieldPalette::dark() : EndfieldPalette::light();
    if (!hwnd_) {
        static bool reg = false;
        if (!reg) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = wnd_proc;
            wc.hInstance = hinst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = L"OkEfCombatDecisionWnd";
            RegisterClassExW(&wc);
            reg = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"OkEfCombatDecisionWnd",
                                L"OK-EF · 战斗决策监视窗", WS_POPUP,
                                80, 120, static_cast<int>(380 * (GetDpiForSystem() / 96.0f)), static_cast<int>(330 * (GetDpiForSystem() / 96.0f)), nullptr, nullptr, hinst, this);
        if (!hwnd_)
            return false;
    }
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    refresh();
    return true;
}

void CombatDecisionWindow::refresh() {
    if (is_visible())
        InvalidateRect(hwnd_, nullptr, FALSE);
}

void CombatDecisionWindow::render() {
    if (!hwnd_ || !d2d_.d2d_factory())
        return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

    if (!rt_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        D2D1_HWND_RENDER_TARGET_PROPERTIES hprops = D2D1::HwndRenderTargetProperties(hwnd_, D2D1::SizeU(w, h));
        if (FAILED(d2d_.d2d_factory()->CreateHwndRenderTarget(props, hprops, &rt_)))
            return;
        rt_->CreateSolidColorBrush(pal_.text, &brush_);
    } else {
        rt_->Resize(D2D1::SizeU(w, h));
    }

    const float sc = (GetDpiForWindow(hwnd_) > 0 ? GetDpiForWindow(hwnd_) : 96u) / 96.0f;
    rt_->SetDpi(96.0f * sc, 96.0f * sc);
    const float fw = static_cast<float>(w) / sc, fh = static_cast<float>(h) / sc;
    rt_->BeginDraw();
    rt_->Clear(pal_.panel);

    d2d_.draw_tri_strip(rt_, brush_, fw, 0.0f, 3.0f);
    brush_->SetColor(pal_.border);
    rt_->DrawRectangle(D2D1::RectF(0.5f, 0.5f, fw - 0.5f, fh - 0.5f), brush_, 1.0f);

    d2d_.draw_text(rt_, brush_, L"COMBAT DECISION STREAM", d2d_.fmt_eyebrow(),
                   D2D1::RectF(14.f, 10.f, fw - 40.f, 24.f), pal_.muted);
    d2d_.draw_text(rt_, brush_, L"实时战斗决策窗口", d2d_.fmt_h2(),
                   D2D1::RectF(14.f, 24.f, fw - 40.f, 44.f), pal_.text);
    d2d_.draw_text(rt_, brush_, L"×", d2d_.fmt_h2(), D2D1::RectF(fw - 34.f, 8.f, fw - 8.f, 34.f),
                   pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);

    CombatDecisionSnapshot snap = engine_.latest_combat_decision();

    wchar_t sp_buf[64]{};
    std::swprintf(sp_buf, 64, L"SKILL GAUGE · %.2f / 3.00", snap.hud.skill_points);
    d2d_.draw_text(rt_, brush_, sp_buf, d2d_.fmt_code(), D2D1::RectF(14.f, 52.f, 230.f, 68.f), pal_.text);

    for (int seg = 0; seg < 3; ++seg) {
        float sx = 14.0f + seg * 116.0f;
        D2D1_RECT_F seg_r = D2D1::RectF(sx, 72.f, sx + 110.f, 82.f);
        brush_->SetColor(pal_.chip);
        rt_->FillRectangle(seg_r, brush_);
        float fill = static_cast<float>(std::clamp(snap.hud.skill_points - seg, 0.0, 1.0));
        if (fill > 0.0f) {
            brush_->SetColor(pal_.signal);
            rt_->FillRectangle(D2D1::RectF(sx, 72.f, sx + 110.f * fill, 82.f), brush_);
        }
    }

    float ux = 14.0f;
    for (int i = 0; i < 4; ++i) {
        wchar_t ubuf[16]{};
        std::swprintf(ubuf, 16, L"ULT#%d", i + 1);
        D2D1_RECT_F ur = D2D1::RectF(ux, 92.f, ux + 58.f, 112.f);
        d2d_.fill_cut_rect(rt_, brush_, ur, 5.f, snap.hud.ult_ready[i] ? pal_.signal : pal_.chip);
        d2d_.draw_text(rt_, brush_, ubuf, d2d_.fmt_code(), ur,
                       snap.hud.ult_ready[i] ? pal_.on_signal : pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        ux += 64.0f;
    }
    D2D1_RECT_F lr = D2D1::RectF(ux, 92.f, fw - 14.f, 112.f);
    d2d_.fill_cut_rect(rt_, brush_, lr, 5.f, snap.hud.link_ready ? hex_color(0x00FFA2) : pal_.chip);
    d2d_.draw_text(rt_, brush_, snap.hud.link_ready ? L"LINK READY" : L"LINK WAIT", d2d_.fmt_code(), lr,
                   snap.hud.link_ready ? hex_color(0x161616) : pal_.muted, DWRITE_TEXT_ALIGNMENT_CENTER);

    D2D1_RECT_F act_r = D2D1::RectF(14.f, 122.f, fw - 14.f, 166.f);
    brush_->SetColor(pal_.canvas);
    rt_->FillRectangle(act_r, brush_);
    d2d_.draw_panel_tab(rt_, brush_, act_r, pal_);
    std::wstring act_w = L"ACTION: " + utf8_to_wide(snap.chosen_action) + L"  [" + utf8_to_wide(snap.mode) + L"]";
    d2d_.draw_text(rt_, brush_, act_w, d2d_.fmt_code(), D2D1::RectF(22.f, 128.f, fw - 22.f, 146.f), pal_.signal);
    d2d_.draw_text(rt_, brush_, utf8_to_wide(snap.reason), d2d_.fmt_caption(),
                   D2D1::RectF(22.f, 146.f, fw - 22.f, 164.f), pal_.muted);

    d2d_.draw_text(rt_, brush_, L"DECISION TIMELINE", d2d_.fmt_eyebrow(), D2D1::RectF(14.f, 174.f, 200.f, 190.f), pal_.muted);
    float ty = 194.0f;
    for (auto it = snap.recent_actions.rbegin(); it != snap.recent_actions.rend() && ty + 16.f < fh - 8.f; ++it) {
        d2d_.draw_text(rt_, brush_, utf8_to_wide(*it), d2d_.fmt_caption(),
                       D2D1::RectF(14.f, ty, fw - 14.f, ty + 16.f), pal_.text);
        ty += 17.0f;
    }

    if (rt_->EndDraw() == D2DERR_RECREATE_TARGET) {
        if (brush_) { brush_->Release(); brush_ = nullptr; }
        rt_->Release();
        rt_ = nullptr;
    }
}

LRESULT CALLBACK CombatDecisionWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<CombatDecisionWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<CombatDecisionWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self)
        return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        self->render();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float sc = (GetDpiForWindow(hwnd) > 0 ? GetDpiForWindow(hwnd) : 96u) / 96.0f;
        float x = GET_X_LPARAM(lp) / sc, y = GET_Y_LPARAM(lp) / sc;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (x >= (rc.right / sc) - 36.f && y <= 36.f) {
            self->hide();
            return 0;
        }
        if (y < 44) {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        break;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// 3. RotationAstModal (Endfield Tactical Modal AST Editor)
// ============================================================================
namespace {

struct AstDialogState {
    D2DResources* d2d{nullptr};
    EndfieldPalette pal{EndfieldPalette::dark()};
    JsonVal ast{JsonVal::array()};
    int selected_idx{0};
    int cond_mode_idx{0};
    int atom_idx{0};
    int action_idx{0};
    bool accepted{false};
    bool closed{false};
    HWND hwnd{nullptr};
    ID2D1HwndRenderTarget* rt{nullptr};
    ID2D1SolidColorBrush* br{nullptr};

    struct HitBtn {
        int id;
        D2D1_RECT_F rect;
    };
    std::vector<HitBtn> buttons;
    int hover_id{-1};
};

static constexpr const char* kAtomChoices[] = {
    "link", "ult1", "ult2", "ult3", "ult4", "skill>=1.0", "skill>=1.5", "skill>=2.0", "skill>=2.5", "skill>=3.0"
};
static constexpr const char* kActionChoices[] = {
    "e", "1", "2", "3", "4", "ult_1", "ult_2", "ult_3", "ult_4", "normal_1.0", "sleep_0.5"
};
static constexpr const wchar_t* kModeLabels[] = {L"单条件 (ATOM)", L"全部满足 (ALL)", L"任一满足 (ANY)", L"取反 (NOT)"};

void render_ast_modal(AstDialogState& st) {
    RECT rc{};
    GetClientRect(st.hwnd, &rc);
    UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
    UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));
    if (!st.rt) {
        if (FAILED(st.d2d->d2d_factory()->CreateHwndRenderTarget(
                D2D1::RenderTargetProperties(), D2D1::HwndRenderTargetProperties(st.hwnd, D2D1::SizeU(w, h)), &st.rt)))
            return;
        st.rt->CreateSolidColorBrush(st.pal.text, &st.br);
    } else {
        st.rt->Resize(D2D1::SizeU(w, h));
    }

    const float sc = (GetDpiForWindow(st.hwnd) > 0 ? GetDpiForWindow(st.hwnd) : 96u) / 96.0f;
    st.rt->SetDpi(96.0f * sc, 96.0f * sc);
    const float fw = static_cast<float>(w) / sc, fh = static_cast<float>(h) / sc;
    st.buttons.clear();
    auto reg_btn = [&](int id, D2D1_RECT_F r) { st.buttons.push_back({id, r}); return r; };

    st.rt->BeginDraw();
    st.rt->Clear(st.pal.canvas);
    st.d2d->draw_tri_strip(st.rt, st.br, fw, 0.f, 3.f);
    st.br->SetColor(st.pal.border);
    st.rt->DrawRectangle(D2D1::RectF(0.5f, 0.5f, fw - 0.5f, fh - 0.5f), st.br, 1.f);

    st.d2d->draw_text(st.rt, st.br, L"CONDITIONAL ROTATION AST EDITOR", st.d2d->fmt_eyebrow(),
                      D2D1::RectF(20.f, 14.f, 360.f, 28.f), st.pal.muted);
    st.d2d->draw_text(st.rt, st.br, L"实时条件轮换序列编辑器", st.d2d->fmt_h1(),
                      D2D1::RectF(20.f, 30.f, 360.f, 58.f), st.pal.text);
    st.d2d->draw_hatch_band(st.rt, st.br, D2D1::RectF(fw - 200.f, 24.f, fw - 20.f, 38.f), st.pal, true);

    D2D1_RECT_F list_r = D2D1::RectF(20.f, 68.f, fw - 20.f, 320.f);
    st.br->SetColor(st.pal.panel);
    st.rt->FillRectangle(list_r, st.br);
    st.br->SetColor(st.pal.border);
    st.rt->DrawRectangle(list_r, st.br, 1.f);
    st.d2d->draw_panel_tab(st.rt, st.br, list_r, st.pal);

    const auto& nodes = st.ast.as_array();
    if (nodes.empty()) {
        st.d2d->draw_text(st.rt, st.br, L"当前序列为空 — 使用下方构建器添加「直接动作」或「IF 实时条件块」",
                          st.d2d->fmt_body(), list_r, st.pal.muted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        float ry = list_r.top + 14.f;
        for (std::size_t i = 0; i < nodes.size() && ry + 34.f < list_r.bottom - 6.f; ++i) {
            D2D1_RECT_F row_r = D2D1::RectF(list_r.left + 10.f, ry, list_r.right - 10.f, ry + 32.f);
            const bool sel = (static_cast<int>(i) == st.selected_idx);
            st.br->SetColor(sel ? st.pal.hover : st.pal.canvas);
            st.rt->FillRectangle(row_r, st.br);
            if (sel) {
                st.br->SetColor(st.pal.signal);
                st.rt->FillRectangle(D2D1::RectF(row_r.left, row_r.top, row_r.left + 4.f, row_r.bottom), st.br);
            }
            reg_btn(1000 + static_cast<int>(i), row_r);

            wchar_t idx_buf[16]{};
            std::swprintf(idx_buf, 16, L"%02zu", i + 1);
            st.d2d->draw_ink_tag(st.rt, st.br, row_r.left + 10.f, ry + 6.f, idx_buf, st.pal);

            std::wstring summary = utf8_to_wide(RotationAst::summarize_node(nodes[i]));
            st.d2d->draw_text(st.rt, st.br, summary, st.d2d->fmt_body(),
                              D2D1::RectF(row_r.left + 48.f, ry, row_r.right - 120.f, ry + 32.f), st.pal.text);

            if (nodes[i].is_object() && nodes[i].contains("if")) {
                bool en = !(nodes[i].find("enabled") && !nodes[i].get("enabled").as_bool(true));
                D2D1_RECT_F sw_r = reg_btn(2000 + static_cast<int>(i),
                                           D2D1::RectF(row_r.right - 96.f, ry + 6.f, row_r.right - 56.f, ry + 26.f));
                st.d2d->draw_switch(st.rt, st.br, sw_r, en, st.hover_id == (2000 + static_cast<int>(i)), st.pal);
            }
            D2D1_RECT_F del_r = reg_btn(3000 + static_cast<int>(i),
                                        D2D1::RectF(row_r.right - 48.f, ry + 5.f, row_r.right - 8.f, ry + 27.f));
            st.d2d->draw_action_button(st.rt, st.br, del_r, L"删除", st.pal,
                                       st.hover_id == (3000 + static_cast<int>(i)) ? 1.f : 0.f, false, true);
            ry += 36.f;
        }
    }

    D2D1_RECT_F bld_r = D2D1::RectF(20.f, 332.f, fw - 20.f, 462.f);
    st.br->SetColor(st.pal.panel);
    st.rt->FillRectangle(bld_r, st.br);
    st.br->SetColor(st.pal.border);
    st.rt->DrawRectangle(bld_r, st.br, 1.f);

    st.d2d->draw_text(st.rt, st.br, L"节点构建器 (切换条件 / 动作并插入序列)", st.d2d->fmt_body_bold(),
                      D2D1::RectF(32.f, 340.f, 420.f, 362.f), st.pal.text);

    std::wstring m_txt = std::wstring(L"组合: ") + kModeLabels[st.cond_mode_idx];
    std::wstring a_txt = L"条件原子: " + utf8_to_wide(kAtomChoices[st.atom_idx]);
    std::wstring t_txt = L"触发动作: " + utf8_to_wide(kActionChoices[st.action_idx]);

    st.d2d->draw_action_button(st.rt, st.br, reg_btn(10, D2D1::RectF(32.f, 368.f, 222.f, 400.f)), m_txt, st.pal,
                               st.hover_id == 10 ? 1.f : 0.f, false, true);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(11, D2D1::RectF(232.f, 368.f, 432.f, 400.f)), a_txt, st.pal,
                               st.hover_id == 11 ? 1.f : 0.f, false, true);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(12, D2D1::RectF(442.f, 368.f, fw - 32.f, 400.f)), t_txt, st.pal,
                               st.hover_id == 12 ? 1.f : 0.f, false, true);

    st.d2d->draw_action_button(st.rt, st.br, reg_btn(20, D2D1::RectF(32.f, 414.f, 192.f, 448.f)), L"+ 插入直接动作",
                               st.pal, st.hover_id == 20 ? 1.f : 0.f, false, false);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(21, D2D1::RectF(204.f, 414.f, 396.f, 448.f)), L"+ 插入 IF 条件块",
                               st.pal, st.hover_id == 21 ? 1.f : 0.f, true, false);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(22, D2D1::RectF(408.f, 414.f, 492.f, 448.f)), L"上移 ↑",
                               st.pal, st.hover_id == 22 ? 1.f : 0.f, false, true);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(23, D2D1::RectF(502.f, 414.f, 586.f, 448.f)), L"下移 ↓",
                               st.pal, st.hover_id == 23 ? 1.f : 0.f, false, true);

    st.d2d->draw_action_button(st.rt, st.br, reg_btn(90, D2D1::RectF(fw - 250.f, fh - 50.f, fw - 140.f, fh - 16.f)),
                               L"取消", st.pal, st.hover_id == 90 ? 1.f : 0.f, false, true);
    st.d2d->draw_action_button(st.rt, st.br, reg_btn(91, D2D1::RectF(fw - 130.f, fh - 50.f, fw - 20.f, fh - 16.f)),
                               L"保存 AST", st.pal, st.hover_id == 91 ? 1.f : 0.f, true, false);

    st.rt->EndDraw();
}

LRESULT CALLBACK ast_modal_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AstDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = static_cast<AstDialogState*>(cs->lpCreateParams);
        st->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
    }
    if (!st)
        return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        render_ast_modal(*st);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const float sc = (GetDpiForWindow(hwnd) > 0 ? GetDpiForWindow(hwnd) : 96u) / 96.0f;
        float mx = static_cast<float>(GET_X_LPARAM(lp)) / sc;
        float my = static_cast<float>(GET_Y_LPARAM(lp)) / sc;
        int hit = -1;
        for (auto it = st->buttons.rbegin(); it != st->buttons.rend(); ++it) {
            if (pt_in_rect(mx, my, it->rect)) {
                hit = it->id;
                break;
            }
        }
        if (hit != st->hover_id) {
            st->hover_id = hit;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float sc = (GetDpiForWindow(hwnd) > 0 ? GetDpiForWindow(hwnd) : 96u) / 96.0f;
        float mx = static_cast<float>(GET_X_LPARAM(lp)) / sc;
        float my = static_cast<float>(GET_Y_LPARAM(lp)) / sc;
        int hit = -1;
        for (auto it = st->buttons.rbegin(); it != st->buttons.rend(); ++it) {
            if (pt_in_rect(mx, my, it->rect)) {
                hit = it->id;
                break;
            }
        }
        if (hit == -1 && my < 58.f) {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        auto& arr = st->ast.as_array_mut();
        if (hit == 10) st->cond_mode_idx = (st->cond_mode_idx + 1) % 4;
        else if (hit == 11) st->atom_idx = (st->atom_idx + 1) % 10;
        else if (hit == 12) st->action_idx = (st->action_idx + 1) % 11;
        else if (hit == 20) {
            arr.emplace_back(kActionChoices[st->action_idx]);
            st->selected_idx = static_cast<int>(arr.size()) - 1;
        } else if (hit == 21) {
            JsonVal cond;
            std::string atom = kAtomChoices[st->atom_idx];
            if (st->cond_mode_idx == 0) {
                cond = JsonVal(atom);
            } else if (st->cond_mode_idx == 1) {
                JsonVal sub = JsonVal::array();
                sub.push_back(JsonVal(atom));
                sub.push_back(JsonVal("link"));
                cond = JsonVal::object();
                cond.set("all", std::move(sub));
            } else if (st->cond_mode_idx == 2) {
                JsonVal sub = JsonVal::array();
                sub.push_back(JsonVal(atom));
                sub.push_back(JsonVal("ult1"));
                cond = JsonVal::object();
                cond.set("any", std::move(sub));
            } else {
                cond = JsonVal::object();
                cond.set("not", JsonVal(atom));
            }
            JsonVal th = JsonVal::array();
            th.push_back(JsonVal(kActionChoices[st->action_idx]));
            JsonVal blk = JsonVal::object();
            blk.set("if", std::move(cond));
            blk.set("then", std::move(th));
            arr.push_back(std::move(blk));
            st->selected_idx = static_cast<int>(arr.size()) - 1;
        } else if (hit == 22 && st->selected_idx > 0 && st->selected_idx < static_cast<int>(arr.size())) {
            std::swap(arr[st->selected_idx], arr[st->selected_idx - 1]);
            st->selected_idx--;
        } else if (hit == 23 && st->selected_idx >= 0 && st->selected_idx + 1 < static_cast<int>(arr.size())) {
            std::swap(arr[st->selected_idx], arr[st->selected_idx + 1]);
            st->selected_idx++;
        } else if (hit >= 1000 && hit < 2000) {
            st->selected_idx = hit - 1000;
        } else if (hit >= 2000 && hit < 3000) {
            int idx = hit - 2000;
            if (idx >= 0 && idx < static_cast<int>(arr.size()) && arr[idx].is_object()) {
                bool cur = !(arr[idx].find("enabled") && !arr[idx].get("enabled").as_bool(true));
                if (cur) arr[idx].set("enabled", JsonVal(false));
                else arr[idx].erase("enabled");
            }
        } else if (hit >= 3000 && hit < 4000) {
            int idx = hit - 3000;
            if (idx >= 0 && idx < static_cast<int>(arr.size())) {
                arr.erase(arr.begin() + idx);
                st->selected_idx = std::clamp(st->selected_idx, 0, std::max(0, static_cast<int>(arr.size()) - 1));
            }
        } else if (hit == 90) {
            st->accepted = false;
            st->closed = true;
        } else if (hit == 91) {
            st->ast = RotationAst::normalize(st->ast);
            st->accepted = true;
            st->closed = true;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            st->accepted = false;
            st->closed = true;
            return 0;
        }
        break;
    case WM_CLOSE:
        st->closed = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

bool RotationAstModal::edit_modal(HINSTANCE hinst, HWND parent, D2DResources& d2d, bool is_dark,
                                  const JsonVal& initial_ast, JsonVal& out_ast) {
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = ast_modal_proc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"OkEfRotationAstModalWnd";
        RegisterClassExW(&wc);
        reg = true;
    }

    AstDialogState st;
    st.d2d = &d2d;
    st.pal = is_dark ? EndfieldPalette::dark() : EndfieldPalette::light();
    st.ast = RotationAst::normalize(initial_ast.is_array() ? initial_ast : JsonVal::array());

    RECT prc{100, 100, 1000, 700};
    if (parent)
        GetWindowRect(parent, &prc);
    const float dsc = (parent ? GetDpiForWindow(parent) : GetDpiForSystem()) / 96.0f;
    const int dw = static_cast<int>(680 * dsc), dh = static_cast<int>(530 * dsc);
    const int dx = prc.left + ((prc.right - prc.left) - dw) / 2;
    const int dy = prc.top + ((prc.bottom - prc.top) - dh) / 2;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"OkEfRotationAstModalWnd", L"实时条件轮换 AST 编辑器",
                               WS_POPUP | WS_VISIBLE, dx, dy, dw, dh, parent, nullptr, hinst, &st);
    if (!dlg)
        return false;
    if (parent)
        EnableWindow(parent, FALSE);

    MSG msg{};
    while (!st.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (st.br) st.br->Release();
    if (st.rt) st.rt->Release();
    if (parent) {
        EnableWindow(parent, TRUE);
        SetForegroundWindow(parent);
    }
    DestroyWindow(dlg);

    if (st.accepted) {
        out_ast = std::move(st.ast);
        return true;
    }
    return false;
}

} // namespace okef::ui
