#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d2d1.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace okef::ui {

inline D2D1_COLOR_F hex_color(std::uint32_t rgb, float alpha = 1.0f) noexcept {
    return D2D1::ColorF(
        static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
        static_cast<float>(rgb & 0xFFu) / 255.0f,
        alpha);
}

// Verbatim from src/gui/EndfieldTheme.py
struct EndfieldPalette {
    bool is_dark{true};

    D2D1_COLOR_F tri_0{hex_color(0xFF00F0)};
    D2D1_COLOR_F tri_1{hex_color(0xFFFA00)};
    D2D1_COLOR_F tri_2{hex_color(0x00FFA2)};

    D2D1_COLOR_F canvas;
    D2D1_COLOR_F navigation;
    D2D1_COLOR_F panel;
    D2D1_COLOR_F hover;
    D2D1_COLOR_F chip;
    D2D1_COLOR_F row_hover;
    D2D1_COLOR_F border;
    D2D1_COLOR_F border_hover;
    D2D1_COLOR_F divider;
    D2D1_COLOR_F text;
    D2D1_COLOR_F muted;
    D2D1_COLOR_F accent;
    D2D1_COLOR_F on_accent;
    D2D1_COLOR_F signal;
    D2D1_COLOR_F on_signal;
    D2D1_COLOR_F go;
    D2D1_COLOR_F on_go;
    D2D1_COLOR_F primary_hover;
    D2D1_COLOR_F primary_pressed;
    D2D1_COLOR_F disabled_bg;
    D2D1_COLOR_F disabled_text;
    D2D1_COLOR_F overlay;
    D2D1_COLOR_F input;
    D2D1_COLOR_F tag_bg;
    D2D1_COLOR_F tag_fg;
    D2D1_COLOR_F danger;
    D2D1_COLOR_F online{hex_color(0x00FFA2)};

    static EndfieldPalette dark() noexcept {
        EndfieldPalette p;
        p.is_dark = true;
        p.canvas = hex_color(0x2D2D2B);
        p.navigation = hex_color(0x2D2D2B);
        p.panel = hex_color(0x373735);
        p.hover = hex_color(0x444442);
        p.chip = hex_color(0x444442);
        p.row_hover = hex_color(0x3D3D3B);
        p.border = hex_color(0x575755);
        p.border_hover = hex_color(0x91918F);
        p.divider = hex_color(0x575755);
        p.text = hex_color(0xECECEB);
        p.muted = hex_color(0xB6B6B5);
        p.accent = hex_color(0xECECEB);
        p.on_accent = hex_color(0x222220);
        p.signal = hex_color(0xFFFA00);
        p.on_signal = hex_color(0x161616);
        p.go = hex_color(0xECECEB);
        p.on_go = hex_color(0x2D2D2B);
        p.primary_hover = hex_color(0xFFFA00);
        p.primary_pressed = hex_color(0xD4D000);
        p.disabled_bg = hex_color(0x3A3A38);
        p.disabled_text = hex_color(0x949492);
        p.overlay = hex_color(0x141412, 160.0f / 255.0f);
        p.input = hex_color(0x31312F);
        p.tag_bg = hex_color(0xECECEB);
        p.tag_fg = hex_color(0x222220);
        p.danger = hex_color(0xFF8A7A);
        return p;
    }

    static EndfieldPalette light() noexcept {
        EndfieldPalette p;
        p.is_dark = false;
        p.canvas = hex_color(0xF4F4F2);
        p.navigation = hex_color(0xF4F4F2);
        p.panel = hex_color(0xFFFFFF);
        p.hover = hex_color(0xE4E4E0);
        p.chip = hex_color(0xE4E4E0);
        p.row_hover = hex_color(0xF4F4F2);
        p.border = hex_color(0xD9D9D6);
        p.border_hover = hex_color(0x8A8A84);
        p.divider = hex_color(0xD9D9D6);
        p.text = hex_color(0x161616);
        p.muted = hex_color(0x5C5C5C);
        p.accent = hex_color(0x161616);
        p.on_accent = hex_color(0xFFFFFF);
        p.signal = hex_color(0xFFFA00);
        p.on_signal = hex_color(0x161616);
        p.go = hex_color(0x161616);
        p.on_go = hex_color(0xFFFFFF);
        p.primary_hover = hex_color(0xFFFA00);
        p.primary_pressed = hex_color(0xE0DC00);
        p.disabled_bg = hex_color(0xECECE8);
        p.disabled_text = hex_color(0x74746C);
        p.overlay = hex_color(0x161616, 100.0f / 255.0f);
        p.input = hex_color(0xFFFFFF);
        p.tag_bg = hex_color(0x161616);
        p.tag_fg = hex_color(0xFFFFFF);
        p.danger = hex_color(0xB3261E);
        return p;
    }
};

// Exact cubic-bezier(0.7, 0.0, 0.2, 1.0) easing from EndfieldActionButton (280ms wipe)
inline float endfield_wipe_bezier(float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    if (t <= 0.0f || t >= 1.0f)
        return t;
    constexpr float x1 = 0.7f, y1 = 0.0f, x2 = 0.2f, y2 = 1.0f;
    auto sample_x = [&](float u) {
        float inv = 1.0f - u;
        return 3.0f * inv * inv * u * x1 + 3.0f * inv * u * u * x2 + u * u * u;
    };
    auto sample_dx = [&](float u) {
        float inv = 1.0f - u;
        return 3.0f * inv * inv * x1 + 6.0f * inv * u * (x2 - x1) + 3.0f * u * u * (1.0f - x2);
    };
    auto sample_y = [&](float u) {
        float inv = 1.0f - u;
        return 3.0f * inv * inv * u * y1 + 3.0f * inv * u * u * y2 + u * u * u;
    };
    float u = t;
    for (int i = 0; i < 6; ++i) {
        float dx = sample_dx(u);
        if (std::fabs(dx) < 1e-5f)
            break;
        u = std::clamp(u - (sample_x(u) - t) / dx, 0.0f, 1.0f);
    }
    return sample_y(u);
}

inline D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float a) noexcept {
    c.a = a;
    return c;
}

inline bool pt_in_rect(float px, float py, const D2D1_RECT_F& r) noexcept {
    return px >= r.left && px < r.right && py >= r.top && py < r.bottom;
}

} // namespace okef::ui
