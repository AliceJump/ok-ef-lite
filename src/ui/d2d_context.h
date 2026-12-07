#pragma once

#include "../core/pak_archive.h"
#include "../vision/vision_avx2.h"
#include "endfield_theme.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_3.h>
#include <wincodec.h>

#include <string>
#include <string_view>

namespace okef::ui {

class D2DResources {
public:
    D2DResources() = default;
    ~D2DResources();

    D2DResources(const D2DResources&) = delete;
    D2DResources& operator=(const D2DResources&) = delete;

    bool init(const PakArchive& pak);
    void shutdown() noexcept;

    ID2D1Factory1* d2d_factory() const noexcept { return d2d_factory_; }
    IDWriteFactory* dwrite_factory() const noexcept { return dwrite_factory_; }
    IWICImagingFactory* wic_factory() const noexcept { return wic_factory_; }

    // Typography formats (Saira in-memory custom font collection + Microsoft YaHei UI)
    IDWriteTextFormat* fmt_brand() const noexcept { return fmt_brand_; }         // Saira 15px ExtraBold
    IDWriteTextFormat* fmt_code() const noexcept { return fmt_code_; }           // Saira 12px SemiBold
    IDWriteTextFormat* fmt_eyebrow() const noexcept { return fmt_eyebrow_; }     // Saira 11px Bold
    IDWriteTextFormat* fmt_metric() const noexcept { return fmt_metric_; }       // Saira 22px Bold
    IDWriteTextFormat* fmt_h1() const noexcept { return fmt_h1_; }               // YaHei UI 22px Bold
    IDWriteTextFormat* fmt_h2() const noexcept { return fmt_h2_; }               // YaHei UI 15px Bold
    IDWriteTextFormat* fmt_body() const noexcept { return fmt_body_; }           // YaHei UI 13px Regular
    IDWriteTextFormat* fmt_body_bold() const noexcept { return fmt_body_bold_; } // YaHei UI 13px SemiBold
    IDWriteTextFormat* fmt_caption() const noexcept { return fmt_caption_; }     // YaHei UI 11.5px Regular
    IDWriteTextFormat* fmt_mono() const noexcept { return fmt_mono_; }           // Consolas 12px Regular

    // Signature Endfield Tactical Drawing Primitives
    ID2D1PathGeometry* create_cut_rect_geometry(const D2D1_RECT_F& r, float cut) const;
    ID2D1PathGeometry* base_contour_geometry() const noexcept { return contour_geom_; }

    void fill_cut_rect(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r, float cut,
                       D2D1_COLOR_F fill_col) const;
    void stroke_cut_rect(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r, float cut,
                         D2D1_COLOR_F border_col, float stroke_w = 1.0f) const;

    // Top 3px TRI_STRIP (#FF00F0, #FFFA00, #00FFA2)
    void draw_tri_strip(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float width, float y = 0.0f, float h = 3.0f) const;

    // Topographic contours on workspace canvas (8 rings top-right + 5 rings bottom-left, 9% ink alpha)
    void paint_contours(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& canvas_rect,
                        const EndfieldPalette& pal) const;

    // EndfieldHatchBand (14px solid ink square + -45deg diagonal hatch lines spaced 9.2px at 22% ink alpha)
    void draw_hatch_band(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& band_rect,
                         const EndfieldPalette& pal, bool leading_block = true) const;

    // EndfieldPanelTab (5px solid ink bar at top-left, width = max(36, round(w * 0.14)))
    void draw_panel_tab(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& panel_rect,
                        const EndfieldPalette& pal) const;

    // EndfieldActionButton with 280ms split-clip left-to-right #FFFA00 signal wipe!
    void draw_action_button(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                            std::wstring_view text, const EndfieldPalette& pal, float wipe_progress,
                            bool is_signal_primary = false, bool is_ghost = false, bool disabled = false,
                            IDWriteTextFormat* custom_fmt = nullptr) const;

    // EndfieldTag: ink number plate ("01") or two-cell strategy chip ("key | value")
    float draw_ink_tag(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y,
                       std::wstring_view code, const EndfieldPalette& pal) const;
    float draw_kv_tag(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y,
                      std::wstring_view key, std::wstring_view val, const EndfieldPalette& pal) const;

    // Sharp 0px Endfield Switch & CheckBox
    void draw_switch(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                     bool checked, bool hovered, const EndfieldPalette& pal) const;
    void draw_checkbox(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                       bool checked, bool hovered, const EndfieldPalette& pal) const;

    // Eye icon ("小眼睛" ParamPreview trigger) & 4-corner reticle reset icon
    void draw_eye_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                       bool hovered, const EndfieldPalette& pal) const;
    void draw_reticle_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                           D2D1_COLOR_F col) const;

    void draw_text(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, std::wstring_view text,
                   IDWriteTextFormat* fmt, const D2D1_RECT_F& r, D2D1_COLOR_F col,
                   DWRITE_TEXT_ALIGNMENT halign = DWRITE_TEXT_ALIGNMENT_LEADING,
                   DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                   bool clip = true) const;

    float measure_text_width(std::wstring_view text, IDWriteTextFormat* fmt, float max_h = 40.0f) const;
    ID2D1Bitmap* create_bitmap_from_frame(ID2D1RenderTarget* rt, const ImageView& img) const;

    const FrameBuffer& app_icon_frame() const noexcept { return icon_frame_; }

private:
    ID2D1Factory1* d2d_factory_{nullptr};
    IDWriteFactory* dwrite_factory_{nullptr};
    IDWriteInMemoryFontFileLoader* mem_font_loader_{nullptr};
    IDWriteFontCollection* saira_collection_{nullptr};
    HANDLE gdi_font_handle_{nullptr};
    IWICImagingFactory* wic_factory_{nullptr};
    ID2D1PathGeometry* contour_geom_{nullptr};

    IDWriteTextFormat* fmt_brand_{nullptr};
    IDWriteTextFormat* fmt_code_{nullptr};
    IDWriteTextFormat* fmt_eyebrow_{nullptr};
    IDWriteTextFormat* fmt_metric_{nullptr};
    IDWriteTextFormat* fmt_h1_{nullptr};
    IDWriteTextFormat* fmt_h2_{nullptr};
    IDWriteTextFormat* fmt_body_{nullptr};
    IDWriteTextFormat* fmt_body_bold_{nullptr};
    IDWriteTextFormat* fmt_caption_{nullptr};
    IDWriteTextFormat* fmt_mono_{nullptr};

    FrameBuffer icon_frame_{};
};

} // namespace okef::ui
