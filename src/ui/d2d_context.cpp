#include "d2d_context.h"

#include <algorithm>
#include <cmath>

namespace okef::ui {

namespace {
template <class T> void safe_release(T*& p) noexcept {
    if (p) {
        p->Release();
        p = nullptr;
    }
}
} // namespace

D2DResources::~D2DResources() {
    shutdown();
}

void D2DResources::shutdown() noexcept {
    safe_release(fmt_brand_);
    safe_release(fmt_code_);
    safe_release(fmt_eyebrow_);
    safe_release(fmt_metric_);
    safe_release(fmt_h1_);
    safe_release(fmt_h2_);
    safe_release(fmt_body_);
    safe_release(fmt_body_bold_);
    safe_release(fmt_caption_);
    safe_release(fmt_mono_);
    safe_release(contour_geom_);
    safe_release(saira_collection_);
    if (dwrite_factory_ && mem_font_loader_) {
        IDWriteFactory5* dw5 = nullptr;
        if (SUCCEEDED(dwrite_factory_->QueryInterface(__uuidof(IDWriteFactory5), reinterpret_cast<void**>(&dw5))) && dw5) {
            dw5->UnregisterFontFileLoader(mem_font_loader_);
            dw5->Release();
        }
    }
    safe_release(mem_font_loader_);
    if (gdi_font_handle_) {
        RemoveFontMemResourceEx(gdi_font_handle_);
        gdi_font_handle_ = nullptr;
    }
    safe_release(dwrite_factory_);
    safe_release(wic_factory_);
    safe_release(d2d_factory_);
}

bool D2DResources::init(const PakArchive& pak) {
    shutdown();
    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &opts,
                                 reinterpret_cast<void**>(&d2d_factory_)))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dwrite_factory_)))) {
        return false;
    }
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic_factory_));

    // Load bundled icons/icon.png from okef.pak
    if (PakView iv = pak.find("icons/icon.png"); iv.valid()) {
        wic_decode_memory(iv.data, iv.size, icon_frame_);
    }

    // Load bundled fonts/Saira.ttf directly from memory-mapped okef.pak via IDWriteFactory5!
    const wchar_t* field_family = L"Segoe UI";
    IDWriteFontCollection* field_coll = nullptr;
    if (PakView fv = pak.find("fonts/Saira.ttf"); fv.valid()) {
        DWORD num_fonts = 0;
        gdi_font_handle_ = AddFontMemResourceEx(const_cast<std::uint8_t*>(fv.data),
                                                static_cast<DWORD>(fv.size), nullptr, &num_fonts);

        IDWriteFactory5* dw5 = nullptr;
        if (SUCCEEDED(dwrite_factory_->QueryInterface(__uuidof(IDWriteFactory5), reinterpret_cast<void**>(&dw5))) && dw5) {
            if (SUCCEEDED(dw5->CreateInMemoryFontFileLoader(&mem_font_loader_)) && mem_font_loader_) {
                if (SUCCEEDED(dw5->RegisterFontFileLoader(mem_font_loader_))) {
                    IDWriteFontFile* font_file = nullptr;
                    if (SUCCEEDED(mem_font_loader_->CreateInMemoryFontFileReference(
                            dw5, fv.data, static_cast<UINT32>(fv.size), nullptr, &font_file)) && font_file) {
                        IDWriteFontSetBuilder1* builder = nullptr;
                        if (SUCCEEDED(dw5->CreateFontSetBuilder(&builder)) && builder) {
                            builder->AddFontFile(font_file);
                            IDWriteFontSet* font_set = nullptr;
                            if (SUCCEEDED(builder->CreateFontSet(&font_set)) && font_set) {
                                IDWriteFontCollection1* coll1 = nullptr;
                                if (SUCCEEDED(dw5->CreateFontCollectionFromFontSet(font_set, &coll1)) && coll1) {
                                    saira_collection_ = coll1;
                                    field_coll = saira_collection_;
                                    field_family = L"Saira";
                                }
                                font_set->Release();
                            }
                            builder->Release();
                        }
                        font_file->Release();
                    }
                }
            }
            dw5->Release();
        }
    }

    auto make_fmt = [&](const wchar_t* fam, IDWriteFontCollection* coll, DWRITE_FONT_WEIGHT w, float sz,
                        IDWriteTextFormat** out, bool nowrap = true) {
        if (FAILED(dwrite_factory_->CreateTextFormat(fam, coll, w, DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL, sz, L"zh-CN", out)) || !*out) {
            dwrite_factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL, sz, L"zh-CN", out);
        }
        if (*out && nowrap) {
            (*out)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            IDWriteInlineObject* ell = nullptr;
            dwrite_factory_->CreateEllipsisTrimmingSign(*out, &ell);
            (*out)->SetTrimming(&trim, ell);
            safe_release(ell);
        }
    };

    make_fmt(field_family, field_coll, DWRITE_FONT_WEIGHT_EXTRA_BOLD, 15.5f, &fmt_brand_);
    make_fmt(field_family, field_coll, DWRITE_FONT_WEIGHT_SEMI_BOLD, 12.0f, &fmt_code_);
    make_fmt(field_family, field_coll, DWRITE_FONT_WEIGHT_BOLD, 11.0f, &fmt_eyebrow_);
    make_fmt(field_family, field_coll, DWRITE_FONT_WEIGHT_BOLD, 22.0f, &fmt_metric_);

    make_fmt(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, 21.0f, &fmt_h1_);
    make_fmt(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD, 14.5f, &fmt_h2_);
    make_fmt(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, 13.0f, &fmt_body_);
    make_fmt(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, &fmt_body_bold_);
    make_fmt(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL, 11.5f, &fmt_caption_);
    make_fmt(L"Consolas", nullptr, DWRITE_FONT_WEIGHT_NORMAL, 12.0f, &fmt_mono_, false);

    // Build closed cubic Bezier topographic base loop from EndfieldPrimitives.py paint_contours:
    // (450,110) -> (610,90; 770,180; 790,320) -> (810,470; 680,590; 510,600)
    // -> (350,610; 190,540; 150,400) -> (110,250; 290,130; 450,110)
    if (SUCCEEDED(d2d_factory_->CreatePathGeometry(&contour_geom_)) && contour_geom_) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(contour_geom_->Open(&sink)) && sink) {
            sink->BeginFigure(D2D1::Point2F(450.f, 110.f), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(610.f, 90.f), D2D1::Point2F(770.f, 180.f), D2D1::Point2F(790.f, 320.f)));
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(810.f, 470.f), D2D1::Point2F(680.f, 590.f), D2D1::Point2F(510.f, 600.f)));
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(350.f, 610.f), D2D1::Point2F(190.f, 540.f), D2D1::Point2F(150.f, 400.f)));
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(110.f, 250.f), D2D1::Point2F(290.f, 130.f), D2D1::Point2F(450.f, 110.f)));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            sink->Release();
        }
    }

    return true;
}

ID2D1PathGeometry* D2DResources::create_cut_rect_geometry(const D2D1_RECT_F& r, float cut) const {
    if (!d2d_factory_)
        return nullptr;
    const float w = std::max(0.0f, r.right - r.left);
    const float h = std::max(0.0f, r.bottom - r.top);
    const float c = std::clamp(cut, 0.0f, std::min(w, h) * 0.48f);
    ID2D1PathGeometry* geom = nullptr;
    if (FAILED(d2d_factory_->CreatePathGeometry(&geom)) || !geom)
        return nullptr;
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(geom->Open(&sink)) && sink) {
        sink->BeginFigure(D2D1::Point2F(r.left, r.top), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(r.right, r.top));
        if (c > 0.5f) {
            sink->AddLine(D2D1::Point2F(r.right, r.bottom - c));
            sink->AddLine(D2D1::Point2F(r.right - c, r.bottom));
        } else {
            sink->AddLine(D2D1::Point2F(r.right, r.bottom));
        }
        sink->AddLine(D2D1::Point2F(r.left, r.bottom));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        sink->Release();
    }
    return geom;
}

void D2DResources::fill_cut_rect(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r, float cut,
                                 D2D1_COLOR_F fill_col) const {
    br->SetColor(fill_col);
    if (cut <= 0.5f) {
        rt->FillRectangle(r, br);
        return;
    }
    if (ID2D1PathGeometry* g = create_cut_rect_geometry(r, cut)) {
        rt->FillGeometry(g, br);
        g->Release();
    }
}

void D2DResources::stroke_cut_rect(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r, float cut,
                                   D2D1_COLOR_F border_col, float stroke_w) const {
    br->SetColor(border_col);
    D2D1_RECT_F inset{r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f};
    if (cut <= 0.5f) {
        rt->DrawRectangle(inset, br, stroke_w);
        return;
    }
    if (ID2D1PathGeometry* g = create_cut_rect_geometry(inset, cut)) {
        rt->DrawGeometry(g, br, stroke_w);
        g->Release();
    }
}

void D2DResources::draw_tri_strip(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float width, float y, float h) const {
    const float w1 = std::floor(width / 3.0f);
    const float w2 = std::floor(width * 2.0f / 3.0f);
    br->SetColor(hex_color(0xFF00F0));
    rt->FillRectangle(D2D1::RectF(0.0f, y, w1, y + h), br);
    br->SetColor(hex_color(0xFFFA00));
    rt->FillRectangle(D2D1::RectF(w1, y, w2, y + h), br);
    br->SetColor(hex_color(0x00FFA2));
    rt->FillRectangle(D2D1::RectF(w2, y, width, y + h), br);
}

void D2DResources::paint_contours(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& canvas_rect,
                                  const EndfieldPalette& pal) const {
    if (!contour_geom_)
        return;
    rt->PushAxisAlignedClip(canvas_rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    D2D1_MATRIX_3X2_F old_tf;
    rt->GetTransform(&old_tf);
    br->SetColor(with_alpha(pal.text, 0.09f));

    const float cw = canvas_rect.right - canvas_rect.left;
    const float ch = canvas_rect.bottom - canvas_rect.top;
    const D2D1_POINT_2F base_center = D2D1::Point2F(470.0f, 355.0f);

    // Cluster 1: Top-right (8 rings, angle=4*i, scale=0.06 + 0.16*i)
    const float tr_cx = canvas_rect.left + cw * 0.86f;
    const float tr_cy = canvas_rect.top + 115.0f;
    for (int i = 0; i < 8; ++i) {
        const float sc = 0.06f + 0.16f * i;
        const float ang = 4.0f * i;
        auto tf = D2D1::Matrix3x2F::Translation(-base_center.x, -base_center.y) *
                  D2D1::Matrix3x2F::Scale(sc, sc) *
                  D2D1::Matrix3x2F::Rotation(ang) *
                  D2D1::Matrix3x2F::Translation(tr_cx, tr_cy) * old_tf;
        rt->SetTransform(tf);
        rt->DrawGeometry(contour_geom_, br, 1.0f);
    }

    // Cluster 2: Bottom-left (5 rings, angle=-6*i, scale=0.10 + 0.20*i)
    const float bl_cx = canvas_rect.left + 110.0f;
    const float bl_cy = canvas_rect.top + ch * 0.86f;
    for (int i = 0; i < 5; ++i) {
        const float sc = 0.10f + 0.20f * i;
        const float ang = -6.0f * i;
        auto tf = D2D1::Matrix3x2F::Translation(-base_center.x, -base_center.y) *
                  D2D1::Matrix3x2F::Scale(sc, sc) *
                  D2D1::Matrix3x2F::Rotation(ang) *
                  D2D1::Matrix3x2F::Translation(bl_cx, bl_cy) * old_tf;
        rt->SetTransform(tf);
        rt->DrawGeometry(contour_geom_, br, 1.0f);
    }

    rt->SetTransform(old_tf);
    rt->PopAxisAlignedClip();
}

void D2DResources::draw_hatch_band(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& band_rect,
                                   const EndfieldPalette& pal, bool leading_block) const {
    const float h = band_rect.bottom - band_rect.top;
    if (h <= 1.0f || band_rect.right <= band_rect.left)
        return;
    float x_start = band_rect.left;
    if (leading_block) {
        br->SetColor(pal.accent);
        rt->FillRectangle(D2D1::RectF(band_rect.left, band_rect.top, band_rect.left + h, band_rect.bottom), br);
        x_start += h + 6.0f;
    }
    D2D1_RECT_F hatch_area = D2D1::RectF(x_start, band_rect.top, band_rect.right, band_rect.bottom);
    if (hatch_area.right <= hatch_area.left)
        return;
    rt->PushAxisAlignedClip(hatch_area, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    br->SetColor(with_alpha(pal.text, 0.22f));
    for (float x = hatch_area.left - h; x < hatch_area.right + h; x += 9.2f) {
        rt->DrawLine(D2D1::Point2F(x, hatch_area.bottom), D2D1::Point2F(x + h, hatch_area.top), br, 1.5f);
    }
    rt->PopAxisAlignedClip();
}

void D2DResources::draw_panel_tab(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& panel_rect,
                                  const EndfieldPalette& pal) const {
    const float pw = panel_rect.right - panel_rect.left;
    const float tw = std::max(36.0f, std::round(pw * 0.14f));
    br->SetColor(pal.accent);
    rt->FillRectangle(D2D1::RectF(panel_rect.left, panel_rect.top, panel_rect.left + tw, panel_rect.top + 5.0f), br);
}

void D2DResources::draw_action_button(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                                      std::wstring_view text, const EndfieldPalette& pal, float wipe_progress,
                                      bool is_signal_primary, bool is_ghost, bool disabled,
                                      IDWriteTextFormat* custom_fmt) const {
    const float h = r.bottom - r.top;
    const float w = r.right - r.left;
    const float cut = (h <= 30.5f) ? 7.0f : 8.0f;
    IDWriteTextFormat* fmt = custom_fmt ? custom_fmt : fmt_body_bold_;

    if (disabled) {
        fill_cut_rect(rt, br, r, cut, pal.disabled_bg);
        stroke_cut_rect(rt, br, r, cut, pal.border, 1.0f);
        draw_text(rt, br, text, fmt, r, pal.disabled_text, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    const float wt = endfield_wipe_bezier(wipe_progress);
    const D2D1_COLOR_F base_bg = is_signal_primary ? pal.signal : (is_ghost ? pal.panel : pal.go);
    const D2D1_COLOR_F base_fg = is_signal_primary ? pal.on_signal : (is_ghost ? pal.text : pal.on_go);
    const D2D1_COLOR_F wipe_bg = is_signal_primary ? pal.accent : pal.signal;
    const D2D1_COLOR_F wipe_fg = is_signal_primary ? pal.on_accent : pal.on_signal;

    if (!is_ghost || wt > 0.001f)
        fill_cut_rect(rt, br, r, cut, base_bg);
    else
        fill_cut_rect(rt, br, r, cut, pal.panel);

    const float split_x = r.left + w * wt;
    if (wt > 0.002f) {
        ID2D1PathGeometry* geom = create_cut_rect_geometry(r, cut);
        if (geom) {
            ID2D1Layer* layer = nullptr;
            if (SUCCEEDED(rt->CreateLayer(nullptr, &layer)) && layer) {
                rt->PushLayer(D2D1::LayerParameters(D2D1::RectF(r.left, r.top, split_x, r.bottom), geom), layer);
                br->SetColor(wipe_bg);
                rt->FillRectangle(D2D1::RectF(r.left, r.top, split_x, r.bottom), br);
                rt->PopLayer();
                layer->Release();
            } else {
                rt->PushAxisAlignedClip(D2D1::RectF(r.left, r.top, split_x, r.bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                fill_cut_rect(rt, br, r, cut, wipe_bg);
                rt->PopAxisAlignedClip();
            }
            geom->Release();
        }
    }

    if (is_ghost) {
        stroke_cut_rect(rt, br, r, cut, wt > 0.1f ? pal.signal : pal.border, 1.0f);
    } else if (is_signal_primary) {
        stroke_cut_rect(rt, br, r, cut, with_alpha(pal.on_signal, 0.25f), 1.0f);
    }

    // Split-clip foreground painting: left wiped half draws wipe_fg (#161616), right unwiped half draws base_fg!
    if (wt <= 0.002f) {
        draw_text(rt, br, text, fmt, r, base_fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (wt >= 0.998f) {
        draw_text(rt, br, text, fmt, r, wipe_fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        rt->PushAxisAlignedClip(D2D1::RectF(r.left, r.top, split_x, r.bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        draw_text(rt, br, text, fmt, r, wipe_fg, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
        rt->PopAxisAlignedClip();

        rt->PushAxisAlignedClip(D2D1::RectF(split_x, r.top, r.right, r.bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        draw_text(rt, br, text, fmt, r, base_fg, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, false);
        rt->PopAxisAlignedClip();
    }
}

float D2DResources::draw_ink_tag(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y,
                                 std::wstring_view code, const EndfieldPalette& pal) const {
    const float tw = std::max(26.0f, measure_text_width(code, fmt_code_) + 12.0f);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + tw, y + 20.0f);
    fill_cut_rect(rt, br, r, 6.0f, pal.tag_bg);
    draw_text(rt, br, code, fmt_code_, r, pal.tag_fg, DWRITE_TEXT_ALIGNMENT_CENTER);
    return tw;
}

float D2DResources::draw_kv_tag(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, float x, float y,
                                std::wstring_view key, std::wstring_view val, const EndfieldPalette& pal) const {
    const float kw = measure_text_width(key, fmt_caption_) + 12.0f;
    const float vw = measure_text_width(val, fmt_caption_) + 14.0f;
    const float total_w = kw + 1.0f + vw;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + total_w, y + 20.0f);
    fill_cut_rect(rt, br, r, 6.0f, pal.chip);
    stroke_cut_rect(rt, br, r, 6.0f, pal.border, 1.0f);

    draw_text(rt, br, key, fmt_caption_, D2D1::RectF(x + 6.0f, y, x + kw, y + 20.0f), pal.muted);
    br->SetColor(with_alpha(pal.text, 0.16f));
    rt->DrawLine(D2D1::Point2F(x + kw, y + 4.0f), D2D1::Point2F(x + kw, y + 16.0f), br, 1.0f);
    draw_text(rt, br, val, fmt_caption_, D2D1::RectF(x + kw + 6.0f, y, r.right - 4.0f, y + 20.0f), pal.text);
    return total_w;
}

void D2DResources::draw_switch(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                               bool checked, bool hovered, const EndfieldPalette& pal) const {
    // 0px sharp rectangular switch: #FFFA00 track + #161616 square knob when ON; chip/border + muted knob when OFF
    br->SetColor(checked ? pal.signal : (hovered ? pal.hover : pal.chip));
    rt->FillRectangle(r, br);
    br->SetColor(checked ? with_alpha(pal.on_signal, 0.35f) : (hovered ? pal.border_hover : pal.border));
    rt->DrawRectangle(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), br, 1.0f);

    const float h = r.bottom - r.top;
    const float side = std::max(8.0f, h - 6.0f);
    const float kx = checked ? (r.right - 3.0f - side) : (r.left + 3.0f);
    br->SetColor(checked ? pal.on_signal : pal.muted);
    rt->FillRectangle(D2D1::RectF(kx, r.top + 3.0f, kx + side, r.top + 3.0f + side), br);
}

void D2DResources::draw_checkbox(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                                 bool checked, bool hovered, const EndfieldPalette& pal) const {
    br->SetColor(checked ? pal.signal : pal.input);
    rt->FillRectangle(r, br);
    br->SetColor(checked ? pal.on_signal : (hovered ? pal.border_hover : pal.border));
    rt->DrawRectangle(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), br, 1.0f);
    if (checked) {
        br->SetColor(pal.on_signal);
        float cx = (r.left + r.right) * 0.5f, cy = (r.top + r.bottom) * 0.5f;
        rt->DrawLine(D2D1::Point2F(cx - 4.0f, cy), D2D1::Point2F(cx - 1.0f, cy + 3.2f), br, 1.8f);
        rt->DrawLine(D2D1::Point2F(cx - 1.0f, cy + 3.2f), D2D1::Point2F(cx + 4.5f, cy - 3.2f), br, 1.8f);
    }
}

void D2DResources::draw_eye_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                                 bool hovered, const EndfieldPalette& pal) const {
    fill_cut_rect(rt, br, r, 5.0f, hovered ? pal.signal : pal.chip);
    stroke_cut_rect(rt, br, r, 5.0f, hovered ? pal.on_signal : pal.border, 1.0f);
    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    br->SetColor(hovered ? pal.on_signal : pal.text);
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 6.5f, 3.8f), br, 1.3f);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.1f, 2.1f), br);
}

void D2DResources::draw_reticle_icon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, const D2D1_RECT_F& r,
                                     D2D1_COLOR_F col) const {
    const float cx = (r.left + r.right) * 0.5f;
    const float cy = (r.top + r.bottom) * 0.5f;
    const float s = 5.5f, arm = 3.2f;
    br->SetColor(col);
    // 4 tactical corner brackets
    rt->DrawLine(D2D1::Point2F(cx - s, cy - s), D2D1::Point2F(cx - s + arm, cy - s), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx - s, cy - s), D2D1::Point2F(cx - s, cy - s + arm), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx + s, cy - s), D2D1::Point2F(cx + s - arm, cy - s), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx + s, cy - s), D2D1::Point2F(cx + s, cy - s + arm), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx - s, cy + s), D2D1::Point2F(cx - s + arm, cy + s), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx - s, cy + s), D2D1::Point2F(cx - s, cy + s - arm), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx + s, cy + s), D2D1::Point2F(cx + s - arm, cy + s), br, 1.3f);
    rt->DrawLine(D2D1::Point2F(cx + s, cy + s), D2D1::Point2F(cx + s, cy + s - arm), br, 1.3f);
    rt->FillRectangle(D2D1::RectF(cx - 1.2f, cy - 1.2f, cx + 1.2f, cy + 1.2f), br);
}

void D2DResources::draw_text(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* br, std::wstring_view text,
                             IDWriteTextFormat* fmt, const D2D1_RECT_F& r, D2D1_COLOR_F col,
                             DWRITE_TEXT_ALIGNMENT halign, DWRITE_PARAGRAPH_ALIGNMENT valign, bool clip) const {
    if (!fmt || text.empty() || r.right <= r.left || r.bottom <= r.top)
        return;
    fmt->SetTextAlignment(halign);
    fmt->SetParagraphAlignment(valign);
    br->SetColor(col);
    rt->DrawText(text.data(), static_cast<UINT32>(text.size()), fmt, r, br,
                 clip ? D2D1_DRAW_TEXT_OPTIONS_CLIP : D2D1_DRAW_TEXT_OPTIONS_NONE);
}

float D2DResources::measure_text_width(std::wstring_view text, IDWriteTextFormat* fmt, float max_h) const {
    if (!dwrite_factory_ || !fmt || text.empty())
        return 0.0f;
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(dwrite_factory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), fmt, 4096.0f, max_h,
                                                 &layout)) || !layout) {
        return static_cast<float>(text.size()) * 8.0f;
    }
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    return m.widthIncludingTrailingWhitespace;
}

ID2D1Bitmap* D2DResources::create_bitmap_from_frame(ID2D1RenderTarget* rt, const ImageView& img) const {
    if (!rt || !img.valid())
        return nullptr;
    // Premultiply BGRA for Direct2D alpha blending
    std::vector<std::uint32_t> premul(static_cast<std::size_t>(img.width) * img.height);
    for (int y = 0; y < img.height; ++y) {
        const auto* srow = img.pixels + static_cast<std::ptrdiff_t>(y) * img.stride;
        auto* drow = premul.data() + static_cast<std::size_t>(y) * img.width;
        for (int x = 0; x < img.width; ++x) {
            std::uint32_t px = srow[x];
            unsigned a = (px >> 24) & 0xFFu;
            unsigned r = ((px >> 16) & 0xFFu) * a / 255u;
            unsigned g = ((px >> 8) & 0xFFu) * a / 255u;
            unsigned b = (px & 0xFFu) * a / 255u;
            drow[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ID2D1Bitmap* bmp = nullptr;
    rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(img.width), static_cast<UINT32>(img.height)),
                     premul.data(), static_cast<UINT32>(img.width * 4), &props, &bmp);
    return bmp;
}

} // namespace okef::ui
