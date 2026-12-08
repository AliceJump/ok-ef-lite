#include "vision_avx2.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <shlwapi.h>
#include <immintrin.h>
#include <intrin.h>
#include <malloc.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace okef {

RectI NormBox::to_pixels(int fw, int fh, int pad_px) const noexcept {
    int px = static_cast<int>(std::floor(x * fw)) - pad_px;
    int py = static_cast<int>(std::floor(y * fh)) - pad_px;
    int pw = static_cast<int>(std::ceil(w * fw)) + pad_px * 2;
    int ph = static_cast<int>(std::ceil(h * fh)) + pad_px * 2;
    int x0 = std::clamp(px, 0, std::max(0, fw - 1));
    int y0 = std::clamp(py, 0, std::max(0, fh - 1));
    int x1 = std::clamp(px + pw, x0 + 1, std::max(1, fw));
    int y1 = std::clamp(py + ph, y0 + 1, std::max(1, fh));
    return {x0, y0, x1 - x0, y1 - y0};
}

ImageView ImageView::subview(RectI r) const noexcept {
    if (!valid())
        return {};
    int x0 = std::clamp(r.x, 0, width);
    int y0 = std::clamp(r.y, 0, height);
    int x1 = std::clamp(r.x + r.w, x0, width);
    int y1 = std::clamp(r.y + r.h, y0, height);
    if (x1 <= x0 || y1 <= y0)
        return {};
    return {pixels + static_cast<std::ptrdiff_t>(y0) * stride + x0, x1 - x0, y1 - y0, stride};
}

void FrameBuffer::allocate(int w, int h, std::uint32_t fill) {
    width = std::max(0, w);
    height = std::max(0, h);
    pixels.assign(static_cast<std::size_t>(width) * height, fill);
}

namespace {

IWICImagingFactory* get_wic_factory() {
    thread_local IWICImagingFactory* tls_fac = nullptr;
    if (!tls_fac) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&tls_fac));
    }
    return tls_fac;
}

bool decode_wic_decoder(IWICImagingFactory* fac, IWICBitmapDecoder* dec, FrameBuffer& out) {
    IWICBitmapFrameDecode* frame = nullptr;
    if (FAILED(dec->GetFrame(0, &frame)) || !frame)
        return false;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (w == 0 || h == 0 || w > 16384 || h > 16384) {
        frame->Release();
        return false;
    }
    IWICFormatConverter* conv = nullptr;
    if (FAILED(fac->CreateFormatConverter(&conv)) || !conv) {
        frame->Release();
        return false;
    }
    HRESULT hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                  WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        conv->Release();
        frame->Release();
        return false;
    }
    out.allocate(static_cast<int>(w), static_cast<int>(h), 0);
    hr = conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.pixels.size() * 4),
                          reinterpret_cast<BYTE*>(out.pixels.data()));
    conv->Release();
    frame->Release();
    return SUCCEEDED(hr);
}

bool decode_oeft_record(const std::uint8_t* rec, std::size_t rec_len, FrameBuffer& out) {
    if (!rec || rec_len < 5)
        return false;
    std::uint16_t w = 0, h = 0;
    std::memcpy(&w, rec, 2);
    std::memcpy(&h, rec + 2, 2);
    const std::uint8_t mode = rec[4];
    if (w == 0 || h == 0 || w > 4096 || h > 4096)
        return false;
    const bool has_alpha = (mode & 0x01u) != 0;
    const int num_planes = has_alpha ? 4 : 3;
    const std::size_t row_stride = static_cast<std::size_t>(w) + 1u;
    const std::size_t plane_bytes = static_cast<std::size_t>(h) * row_stride;
    if (5u + static_cast<std::size_t>(num_planes) * plane_bytes != rec_len)
        return false;

    const std::size_t npix = static_cast<std::size_t>(w) * h;
    std::vector<std::uint8_t> planes[4];
    for (int p = 0; p < num_planes; ++p) {
        planes[p].assign(npix, 0);
        const std::uint8_t* src_p = rec + 5u + static_cast<std::size_t>(p) * plane_bytes;
        for (int y = 0; y < h; ++y) {
            const std::uint8_t ftype = src_p[static_cast<std::size_t>(y) * row_stride];
            const std::uint8_t* frow = src_p + static_cast<std::size_t>(y) * row_stride + 1u;
            std::uint8_t* cur = planes[p].data() + static_cast<std::size_t>(y) * w;
            const std::uint8_t* prev = (y > 0) ? (cur - w) : nullptr;
            for (int x = 0; x < w; ++x) {
                const int a = (x > 0) ? cur[x - 1] : 0;
                const int b = prev ? prev[x] : 0;
                const int c = (prev && x > 0) ? prev[x - 1] : 0;
                int pred = 0;
                switch (ftype) {
                case 0: pred = 0; break;
                case 1: pred = a; break;
                case 2: pred = b; break;
                case 3: pred = (a + b) >> 1; break;
                case 4: {
                    const int pv = a + b - c;
                    const int pa = std::abs(pv - a);
                    const int pb = std::abs(pv - b);
                    const int pc = std::abs(pv - c);
                    pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
                    break;
                }
                default: return false;
                }
                cur[x] = static_cast<std::uint8_t>((frow[x] + pred) & 0xFF);
            }
        }
    }

    out.allocate(w, h, 0);
    const std::uint8_t* g_pl = planes[0].data();
    const std::uint8_t* dr_pl = planes[1].data();
    const std::uint8_t* db_pl = planes[2].data();
    const std::uint8_t* a_pl = has_alpha ? planes[3].data() : nullptr;
    for (std::size_t i = 0; i < npix; ++i) {
        const std::uint32_t g = g_pl[i];
        const std::uint32_t r = (dr_pl[i] + g) & 0xFFu;
        const std::uint32_t b = (db_pl[i] + g) & 0xFFu;
        const std::uint32_t a = a_pl ? a_pl[i] : 255u;
        out.pixels[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    return true;
}

inline std::uint8_t pixel_luma(std::uint32_t bgra) noexcept {
    const unsigned b = bgra & 0xFFu;
    const unsigned g = (bgra >> 8) & 0xFFu;
    const unsigned r = (bgra >> 16) & 0xFFu;
    return static_cast<std::uint8_t>((r * 77u + g * 150u + b * 29u) >> 8);
}

inline float hsum256_ps(__m256 v) noexcept {
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_add_ps(s, _mm_movehl_ps(s, s));
    s = _mm_add_ss(s, _mm_shuffle_ps(s, s, 1));
    return _mm_cvtss_f32(s);
}

} // namespace

bool wic_decode_memory(const void* data, std::size_t size, FrameBuffer& out) {
    if (!data || size == 0)
        return false;
    auto* fac = get_wic_factory();
    if (!fac)
        return false;
    IWICStream* stream = nullptr;
    if (FAILED(fac->CreateStream(&stream)) || !stream)
        return false;
    HRESULT hr = stream->InitializeFromMemory(reinterpret_cast<WICInProcPointer>(const_cast<void*>(data)),
                                              static_cast<DWORD>(size));
    if (FAILED(hr)) {
        stream->Release();
        return false;
    }
    IWICBitmapDecoder* dec = nullptr;
    hr = fac->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec);
    if (FAILED(hr) || !dec) {
        stream->Release();
        return false;
    }
    bool ok = decode_wic_decoder(fac, dec, out);
    dec->Release();
    stream->Release();
    return ok;
}

bool wic_encode_png_memory(const ImageView& img, std::vector<std::uint8_t>& out) {
    out.clear();
    if (!img.valid())
        return false;
    auto* fac = get_wic_factory();
    if (!fac)
        return false;
    IStream* mem = SHCreateMemStream(nullptr, 0);
    if (!mem)
        return false;
    IWICBitmapEncoder* enc = nullptr;
    if (FAILED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || !enc) {
        mem->Release();
        return false;
    }
    bool ok = false;
    if (SUCCEEDED(enc->Initialize(mem, WICBitmapEncoderNoCache))) {
        IWICBitmapFrameEncode* frame = nullptr;
        IPropertyBag2* bag = nullptr;
        if (SUCCEEDED(enc->CreateNewFrame(&frame, &bag)) && frame) {
            if (bag)
                bag->Release();
            if (SUCCEEDED(frame->Initialize(nullptr)) &&
                SUCCEEDED(frame->SetSize(static_cast<UINT>(img.width), static_cast<UINT>(img.height)))) {
                WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
                frame->SetPixelFormat(&fmt);
                if (SUCCEEDED(frame->WritePixels(
                        static_cast<UINT>(img.height), static_cast<UINT>(img.stride * 4),
                        static_cast<UINT>(img.stride * img.height * 4),
                        reinterpret_cast<BYTE*>(const_cast<std::uint32_t*>(img.pixels)))) &&
                    SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit())) {
                    STATSTG st{};
                    if (SUCCEEDED(mem->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0) {
                        out.resize(static_cast<std::size_t>(st.cbSize.QuadPart));
                        LARGE_INTEGER zero{};
                        mem->Seek(zero, STREAM_SEEK_SET, nullptr);
                        ULONG got = 0;
                        ok = SUCCEEDED(mem->Read(out.data(), static_cast<ULONG>(out.size()), &got)) &&
                             got == out.size();
                    }
                }
            }
            frame->Release();
        }
    }
    enc->Release();
    mem->Release();
    return ok;
}

bool wic_encode_png_file(const ImageView& img, const std::filesystem::path& path) {
    std::vector<std::uint8_t> bytes;
    if (!wic_encode_png_memory(img, bytes))
        return false;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE)
        return false;
    DWORD written = 0;
    bool ok = WriteFile(hf, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
              written == bytes.size();
    CloseHandle(hf);
    return ok;
}

FrameBuffer resize_bilinear(const ImageView& src, int dst_w, int dst_h) {
    FrameBuffer dst;
    if (!src.valid() || dst_w <= 0 || dst_h <= 0)
        return dst;
    dst.allocate(dst_w, dst_h);
    const double sx = static_cast<double>(src.width) / dst_w;
    const double sy = static_cast<double>(src.height) / dst_h;
    for (int y = 0; y < dst_h; ++y) {
        double fy = (y + 0.5) * sy - 0.5;
        int iy = std::clamp(static_cast<int>(std::floor(fy)), 0, src.height - 1);
        int ny = std::min(iy + 1, src.height - 1);
        double wy = std::clamp(fy - iy, 0.0, 1.0);
        const std::uint32_t* r0 = src.pixels + static_cast<std::ptrdiff_t>(iy) * src.stride;
        const std::uint32_t* r1 = src.pixels + static_cast<std::ptrdiff_t>(ny) * src.stride;
        std::uint32_t* out_row = dst.pixels.data() + static_cast<std::size_t>(y) * dst_w;
        for (int x = 0; x < dst_w; ++x) {
            double fx = (x + 0.5) * sx - 0.5;
            int ix = std::clamp(static_cast<int>(std::floor(fx)), 0, src.width - 1);
            int nx = std::min(ix + 1, src.width - 1);
            double wx = std::clamp(fx - ix, 0.0, 1.0);
            std::uint32_t p00 = r0[ix], p01 = r0[nx], p10 = r1[ix], p11 = r1[nx];
            std::uint32_t res = 0;
            for (int s : {0, 8, 16, 24}) {
                double top = ((p00 >> s) & 255u) * (1.0 - wx) + ((p01 >> s) & 255u) * wx;
                double bot = ((p10 >> s) & 255u) * (1.0 - wx) + ((p11 >> s) & 255u) * wx;
                unsigned v = static_cast<unsigned>(std::clamp(std::nearbyint(top * (1.0 - wy) + bot * wy), 0.0, 255.0));
                res |= (v << s);
            }
            out_row[x] = res;
        }
    }
    return dst;
}

FrameBuffer resize_rgb_bilinear_alpha_nearest(const ImageView& src, int dst_w, int dst_h) {
    FrameBuffer dst;
    if (!src.valid() || dst_w <= 0 || dst_h <= 0)
        return dst;
    dst.allocate(dst_w, dst_h, 0);
    const double sx = static_cast<double>(src.width) / dst_w;
    const double sy = static_cast<double>(src.height) / dst_h;
    for (int y = 0; y < dst_h; ++y) {
        const double fy = (y + 0.5) * sy - 0.5;
        const int iy = std::clamp(static_cast<int>(std::floor(fy)), 0, src.height - 1);
        const int ny = std::min(iy + 1, src.height - 1);
        const double wy = std::clamp(fy - iy, 0.0, 1.0);
        const int ay = std::clamp(static_cast<int>(std::floor((y + 0.5) * sy)), 0, src.height - 1);
        const std::uint32_t* r0 = src.pixels + static_cast<std::ptrdiff_t>(iy) * src.stride;
        const std::uint32_t* r1 = src.pixels + static_cast<std::ptrdiff_t>(ny) * src.stride;
        const std::uint32_t* ra = src.pixels + static_cast<std::ptrdiff_t>(ay) * src.stride;
        std::uint32_t* out_row = dst.pixels.data() + static_cast<std::size_t>(y) * dst_w;
        for (int x = 0; x < dst_w; ++x) {
            const double fx = (x + 0.5) * sx - 0.5;
            const int ix = std::clamp(static_cast<int>(std::floor(fx)), 0, src.width - 1);
            const int nx = std::min(ix + 1, src.width - 1);
            const double wx = std::clamp(fx - ix, 0.0, 1.0);
            const int ax = std::clamp(static_cast<int>(std::floor((x + 0.5) * sx)), 0, src.width - 1);
            const std::uint32_t p00 = r0[ix], p01 = r0[nx], p10 = r1[ix], p11 = r1[nx];
            std::uint32_t res = ra[ax] & 0xFF000000u;
            for (int s : {0, 8, 16}) {
                const double top = ((p00 >> s) & 255u) * (1.0 - wx) + ((p01 >> s) & 255u) * wx;
                const double bot = ((p10 >> s) & 255u) * (1.0 - wx) + ((p11 >> s) & 255u) * wx;
                const unsigned v = static_cast<unsigned>(std::clamp(std::nearbyint(top * (1.0 - wy) + bot * wy), 0.0, 255.0));
                res |= (v << s);
            }
            out_row[x] = res;
        }
    }
    return dst;
}

namespace {

struct PreparedNeedle {
    int w{0}, h{0};
    int valid_count{0};
    std::vector<float> zero_mean;
    std::vector<float> mask;
    float norm{0.0f};
};

PreparedNeedle prepare_needle(const ImageView& needle) {
    PreparedNeedle pn;
    pn.w = needle.width;
    pn.h = needle.height;
    const std::size_t n = static_cast<std::size_t>(pn.w) * pn.h;
    pn.zero_mean.assign(n, 0.0f);
    pn.mask.assign(n, 0.0f);

    double sum = 0.0;
    for (int y = 0; y < pn.h; ++y) {
        const auto* row = needle.pixels + static_cast<std::ptrdiff_t>(y) * needle.stride;
        for (int x = 0; x < pn.w; ++x) {
            std::uint32_t px = row[x];
            if (((px >> 24) & 0xFFu) >= 96u) {
                float l = static_cast<float>(pixel_luma(px));
                pn.zero_mean[static_cast<std::size_t>(y) * pn.w + x] = l;
                pn.mask[static_cast<std::size_t>(y) * pn.w + x] = 1.0f;
                sum += l;
                pn.valid_count++;
            }
        }
    }
    if (pn.valid_count < 4)
        return pn;
    const float mean = static_cast<float>(sum / pn.valid_count);
    double sq = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        if (pn.mask[i] > 0.5f) {
            float d = pn.zero_mean[i] - mean;
            pn.zero_mean[i] = d;
            sq += static_cast<double>(d) * d;
        } else {
            pn.zero_mean[i] = 0.0f;
        }
    }
    pn.norm = static_cast<float>(std::sqrt(sq));
    return pn;
}

double zncc_at_avx2(const float* hay, int hay_stride, int ox, int oy, const PreparedNeedle& pn) noexcept {
    if (pn.norm <= 1e-5f || pn.valid_count < 4)
        return 0.0;
    __m256 v_dot = _mm256_setzero_ps();
    __m256 v_sum = _mm256_setzero_ps();
    __m256 v_sq = _mm256_setzero_ps();
    float s_dot = 0.0f, s_sum = 0.0f, s_sq = 0.0f;

    for (int y = 0; y < pn.h; ++y) {
        const float* hrow = hay + static_cast<std::ptrdiff_t>(oy + y) * hay_stride + ox;
        const float* trow = pn.zero_mean.data() + static_cast<std::ptrdiff_t>(y) * pn.w;
        const float* mrow = pn.mask.data() + static_cast<std::ptrdiff_t>(y) * pn.w;
        int x = 0;
        for (; x + 7 < pn.w; x += 8) {
            __m256 hv = _mm256_loadu_ps(hrow + x);
            __m256 tv = _mm256_loadu_ps(trow + x);
            __m256 mv = _mm256_loadu_ps(mrow + x);
            __m256 h_masked = _mm256_mul_ps(hv, mv);
            v_dot = _mm256_fmadd_ps(hv, tv, v_dot);
            v_sum = _mm256_add_ps(h_masked, v_sum);
            v_sq = _mm256_fmadd_ps(h_masked, h_masked, v_sq);
        }
        for (; x < pn.w; ++x) {
            float hm = hrow[x] * mrow[x];
            s_dot += hrow[x] * trow[x];
            s_sum += hm;
            s_sq += hm * hm;
        }
    }
    const float dot = hsum256_ps(v_dot) + s_dot;
    const float sum = hsum256_ps(v_sum) + s_sum;
    const float sq = hsum256_ps(v_sq) + s_sq;
    const float var_h = sq - (sum * sum) / static_cast<float>(pn.valid_count);
    if (var_h <= 1e-4f)
        return 0.0;
    return static_cast<double>(dot / (std::sqrt(var_h) * pn.norm));
}

} // namespace

MatchHit match_template_zncc_avx2(const ImageView& haystack, const ImageView& needle, double threshold, RectI roi) {
    MatchHit hit;
    if (!haystack.valid() || !needle.valid())
        return hit;
    ImageView sub = roi.empty() ? haystack : haystack.subview(roi);
    const int base_x = roi.empty() ? 0 : std::clamp(roi.x, 0, haystack.width);
    const int base_y = roi.empty() ? 0 : std::clamp(roi.y, 0, haystack.height);
    if (!sub.valid() || sub.width < needle.width || sub.height < needle.height)
        return hit;

    PreparedNeedle pn = prepare_needle(needle);
    if (pn.norm <= 1e-5f)
        return hit;

    std::vector<float> hay_luma(static_cast<std::size_t>(sub.width) * sub.height);
    for (int y = 0; y < sub.height; ++y) {
        const auto* srow = sub.pixels + static_cast<std::ptrdiff_t>(y) * sub.stride;
        float* drow = hay_luma.data() + static_cast<std::size_t>(y) * sub.width;
        for (int x = 0; x < sub.width; ++x)
            drow[x] = static_cast<float>(pixel_luma(srow[x]));
    }

    const int max_x = sub.width - needle.width;
    const int max_y = sub.height - needle.height;
    const int step = (max_x * max_y > 4096 && needle.width >= 12 && needle.height >= 12) ? 2 : 1;

    int best_x = 0, best_y = 0;
    double best_score = -1.0;

    for (int y = 0; y <= max_y; y += step) {
        for (int x = 0; x <= max_x; x += step) {
            double sc = zncc_at_avx2(hay_luma.data(), sub.width, x, y, pn);
            if (sc > best_score) {
                best_score = sc;
                best_x = x;
                best_y = y;
            }
        }
    }

    if (step > 1) {
        int rx0 = std::max(0, best_x - step);
        int rx1 = std::min(max_x, best_x + step);
        int ry0 = std::max(0, best_y - step);
        int ry1 = std::min(max_y, best_y + step);
        for (int y = ry0; y <= ry1; ++y) {
            for (int x = rx0; x <= rx1; ++x) {
                double sc = zncc_at_avx2(hay_luma.data(), sub.width, x, y, pn);
                if (sc > best_score) {
                    best_score = sc;
                    best_x = x;
                    best_y = y;
                }
            }
        }
    }

    hit.score = best_score;
    hit.box = {base_x + best_x, base_y + best_y, needle.width, needle.height};
    hit.found = (best_score >= threshold);
    return hit;
}

FrameBuffer rotate_arrow_template(const ImageView& src, double angle_deg) {
    FrameBuffer dst;
    if (!src.valid())
        return dst;

    // Match upstream ArrowAngleMatcher template_center=(12, 12) on 24x30 -> normalized pivot (0.5, 0.4)
    const double scx = src.width * 0.5;
    const double scy = src.height * 0.4;
    double max_r = 0.0;
    const double corners[4][2] = {
        {0.0, 0.0},
        {static_cast<double>(src.width), 0.0},
        {0.0, static_cast<double>(src.height)},
        {static_cast<double>(src.width), static_cast<double>(src.height)},
    };
    for (const auto& c : corners)
        max_r = std::max(max_r, std::hypot(c[0] - scx, c[1] - scy));

    const int side = std::max({src.width, src.height, static_cast<int>(std::ceil(max_r * 2.0)) + 2});
    FrameBuffer canvas;
    canvas.allocate(side, side, 0);

    // Preserve fractional phase of pivot so 0 deg lands on exact integer coordinates
    const double dcx = std::floor(side * 0.5) + (scx - std::floor(scx));
    const double dcy = std::floor(side * 0.5) + (scy - std::floor(scy));

    const double rad = -angle_deg * (3.14159265358979323846 / 180.0);
    const double cs = std::cos(rad), sn = std::sin(rad);

    int min_x = side, min_y = side, max_x = -1, max_y = -1;
    for (int y = 0; y < side; ++y) {
        const double dy = (y + 0.5) - dcy;
        for (int x = 0; x < side; ++x) {
            const double dx = (x + 0.5) - dcx;
            const double sx = cs * dx - sn * dy + scx - 0.5;
            const double sy = sn * dx + cs * dy + scy - 0.5;

            const int nax = static_cast<int>(std::llround(sx));
            const int nay = static_cast<int>(std::llround(sy));
            if (nax < 0 || nay < 0 || nax >= src.width || nay >= src.height)
                continue;

            const unsigned alpha = (src.pixels[static_cast<std::ptrdiff_t>(nay) * src.stride + nax] >> 24) & 0xFFu;
            if (alpha <= 8u)
                continue;

            const double csx = std::clamp(sx, 0.0, static_cast<double>(src.width - 1));
            const double csy = std::clamp(sy, 0.0, static_cast<double>(src.height - 1));
            const int ix = static_cast<int>(std::floor(csx));
            const int iy = static_cast<int>(std::floor(csy));
            const int nx = std::min(ix + 1, src.width - 1);
            const int ny = std::min(iy + 1, src.height - 1);
            const double wx = csx - ix;
            const double wy = csy - iy;

            const std::uint32_t p00 = src.pixels[static_cast<std::ptrdiff_t>(iy) * src.stride + ix];
            const std::uint32_t p01 = src.pixels[static_cast<std::ptrdiff_t>(iy) * src.stride + nx];
            const std::uint32_t p10 = src.pixels[static_cast<std::ptrdiff_t>(ny) * src.stride + ix];
            const std::uint32_t p11 = src.pixels[static_cast<std::ptrdiff_t>(ny) * src.stride + nx];

            std::uint32_t out = (alpha << 24);
            for (int s : {0, 8, 16}) {
                const double top = ((p00 >> s) & 255u) * (1.0 - wx) + ((p01 >> s) & 255u) * wx;
                const double bot = ((p10 >> s) & 255u) * (1.0 - wx) + ((p11 >> s) & 255u) * wx;
                const unsigned v = static_cast<unsigned>(std::clamp(std::nearbyint(top * (1.0 - wy) + bot * wy), 0.0, 255.0));
                out |= (v << s);
            }
            canvas.pixels[static_cast<std::size_t>(y) * side + x] = out;
            min_x = std::min(min_x, x);
            min_y = std::min(min_y, y);
            max_x = std::max(max_x, x);
            max_y = std::max(max_y, y);
        }
    }

    if (max_x < min_x || max_y < min_y)
        return canvas;

    const int cw = max_x - min_x + 1;
    const int ch = max_y - min_y + 1;
    dst.allocate(cw, ch, 0);
    for (int y = 0; y < ch; ++y) {
        const auto* srow = canvas.pixels.data() + static_cast<std::size_t>(min_y + y) * side + min_x;
        auto* drow = dst.pixels.data() + static_cast<std::size_t>(y) * cw;
        std::copy_n(srow, cw, drow);
    }
    return dst;
}

ArrowHeadingResult detect_arrow_heading(const ImageView& minimap_center, const ImageView& arrow_tpl, double min_score) {
    ArrowHeadingResult res;
    if (!minimap_center.valid() || !arrow_tpl.valid())
        return res;
    if (minimap_center.width < 4 || minimap_center.height < 4)
        return res;

    std::vector<float> hay_luma(static_cast<std::size_t>(minimap_center.width) * minimap_center.height);
    for (int y = 0; y < minimap_center.height; ++y) {
        const auto* srow = minimap_center.pixels + static_cast<std::ptrdiff_t>(y) * minimap_center.stride;
        float* drow = hay_luma.data() + static_cast<std::size_t>(y) * minimap_center.width;
        for (int x = 0; x < minimap_center.width; ++x)
            drow[x] = static_cast<float>(pixel_luma(srow[x]));
    }

    auto eval_angle = [&](double deg, int center_hint_x, int center_hint_y, int radius_px,
                          int& out_cx, int& out_cy) -> double {
        FrameBuffer rot = rotate_arrow_template(arrow_tpl, deg);
        ImageView rv = rot.view();
        if (!rv.valid())
            return -1.0;
        if (rv.width > minimap_center.width || rv.height > minimap_center.height) {
            const int nw = std::min(rv.width, minimap_center.width);
            const int nh = std::min(rv.height, minimap_center.height);
            rv = rv.subview({(rv.width - nw) / 2, (rv.height - nh) / 2, nw, nh});
        }
        PreparedNeedle pn = prepare_needle(rv);
        if (pn.norm <= 1e-5f)
            return -1.0;

        const int max_x = minimap_center.width - rv.width;
        const int max_y = minimap_center.height - rv.height;
        int x0 = 0, x1 = max_x, y0 = 0, y1 = max_y;
        if (radius_px >= 0) {
            const int est_x = center_hint_x - rv.width / 2;
            const int est_y = center_hint_y - rv.height / 2;
            x0 = std::clamp(est_x - radius_px, 0, max_x);
            x1 = std::clamp(est_x + radius_px, 0, max_x);
            y0 = std::clamp(est_y - radius_px, 0, max_y);
            y1 = std::clamp(est_y + radius_px, 0, max_y);
        }

        double best = -1.0;
        int bx = x0, by = y0;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const double sc = zncc_at_avx2(hay_luma.data(), minimap_center.width, x, y, pn);
                if (sc > best) {
                    best = sc;
                    bx = x;
                    by = y;
                }
            }
        }
        out_cx = bx + rv.width / 2;
        out_cy = by + rv.height / 2;
        return best;
    };

    // Stage 1: Coarse search across 36 angles (10 deg step)
    double best_coarse_angle = 0.0;
    double best_score = -1.0;
    int coarse_cx = minimap_center.width / 2;
    int coarse_cy = minimap_center.height / 2;

    for (int deg = 0; deg < 360; deg += 10) {
        int cx = 0, cy = 0;
        const double sc = eval_angle(static_cast<double>(deg), 0, 0, -1, cx, cy);
        if (sc > best_score) {
            best_score = sc;
            best_coarse_angle = static_cast<double>(deg);
            coarse_cx = cx;
            coarse_cy = cy;
        }
    }

    double best_angle = best_coarse_angle;
    if (best_score >= 0.30) {
        // Stage 2: Fine search within +/- 10.0 deg at 0.5 deg step (with [0, 360) wrap)
        for (int step = -20; step <= 20; ++step) {
            if (step == 0)
                continue;
            double deg = std::fmod(best_coarse_angle + step * 0.5 + 360.0, 360.0);
            if (deg < 0.0)
                deg += 360.0;
            int cx = 0, cy = 0;
            const double sc = eval_angle(deg, coarse_cx, coarse_cy, 5, cx, cy);
            if (sc > best_score) {
                best_score = sc;
                best_angle = deg;
            }
        }
    }

    res.angle_deg = best_angle;
    res.score = best_score;
    res.valid = (best_score >= min_score);
    return res;
}

CombatHudSnapshot analyze_combat_hud(const ImageView& frame) {
    CombatHudSnapshot snap;
    if (!frame.valid() || frame.width < 320 || frame.height < 180)
        return snap;

    RectI skill_roi = NormBox{0.435, 0.892, 0.130, 0.020}.to_pixels(frame.width, frame.height);
    ImageView sv = frame.subview(skill_roi);
    if (sv.valid()) {
        int filled_cols = 0;
        for (int x = 0; x < sv.width; ++x) {
            int bright_yellow = 0;
            for (int y = 0; y < sv.height; ++y) {
                std::uint32_t px = sv.pixels[static_cast<std::ptrdiff_t>(y) * sv.stride + x];
                unsigned b = px & 0xFFu, g = (px >> 8) & 0xFFu, r = (px >> 16) & 0xFFu;
                if (r >= 200u && g >= 180u && b <= 115u)
                    bright_yellow++;
            }
            if (bright_yellow * 3 >= sv.height)
                filled_cols++;
        }
        snap.skill_points = std::clamp(3.0 * static_cast<double>(filled_cols) / std::max(1, sv.width), 0.0, 3.0);
    }

    RectI link_roi = NormBox{0.775, 0.720, 0.055, 0.095}.to_pixels(frame.width, frame.height);
    ImageView lv = frame.subview(link_roi);
    if (lv.valid()) {
        int glow = 0, total = lv.width * lv.height;
        for (int y = 0; y < lv.height; ++y) {
            const auto* row = lv.pixels + static_cast<std::ptrdiff_t>(y) * lv.stride;
            for (int x = 0; x < lv.width; ++x) {
                unsigned b = row[x] & 0xFFu, g = (row[x] >> 8) & 0xFFu, r = (row[x] >> 16) & 0xFFu;
                if ((r > 220u && g > 205u) || (g > 220u && b > 180u))
                    glow++;
            }
        }
        snap.link_ready = (total > 0 && glow * 10 >= total);
        snap.pulse_active = (total > 0 && glow * 6 >= total);
    }

    for (int i = 0; i < 4; ++i) {
        double ny = 0.25 + i * 0.11;
        RectI uroi = NormBox{0.915, ny, 0.065, 0.085}.to_pixels(frame.width, frame.height);
        ImageView uv = frame.subview(uroi);
        if (!uv.valid())
            continue;
        int ready_px = 0, total = uv.width * uv.height;
        for (int y = 0; y < uv.height; ++y) {
            const auto* row = uv.pixels + static_cast<std::ptrdiff_t>(y) * uv.stride;
            for (int x = 0; x < uv.width; ++x) {
                unsigned b = row[x] & 0xFFu, g = (row[x] >> 8) & 0xFFu, r = (row[x] >> 16) & 0xFFu;
                if (r > 230u && g > 210u && b < 90u)
                    ready_px++;
            }
        }
        snap.ult_ready[i] = (total > 0 && ready_px * 12 >= total);
    }

    RectI hp_roi = NormBox{0.340, 0.055, 0.320, 0.022}.to_pixels(frame.width, frame.height);
    ImageView hv = frame.subview(hp_roi);
    if (hv.valid()) {
        int hp_cols = 0, stag_cols = 0;
        for (int x = 0; x < hv.width; ++x) {
            bool has_red = false, has_white_gray = false;
            for (int y = 0; y < hv.height; ++y) {
                std::uint32_t px = hv.pixels[static_cast<std::ptrdiff_t>(y) * hv.stride + x];
                unsigned b = px & 0xFFu, g = (px >> 8) & 0xFFu, r = (px >> 16) & 0xFFu;
                if (r > 180u && g < 95u && b < 95u)
                    has_red = true;
                if (r > 205u && g > 205u && b > 190u)
                    has_white_gray = true;
            }
            if (has_red) hp_cols++;
            if (has_white_gray) stag_cols++;
        }
        snap.enemy_hp_ratio = static_cast<double>(hp_cols) / std::max(1, hv.width);
        snap.enemy_stagger_ratio = static_cast<double>(stag_cols) / std::max(1, hv.width);
    }

    return snap;
}


double calculate_color_percentage(const ImageView& frame, RectI roi,
                                  std::uint8_t r_min, std::uint8_t r_max,
                                  std::uint8_t g_min, std::uint8_t g_max,
                                  std::uint8_t b_min, std::uint8_t b_max) noexcept {
    if (!frame.valid())
        return 0.0;
    ImageView sub = roi.empty() ? frame : frame.subview(roi);
    if (!sub.valid())
        return 0.0;
    std::size_t matched = 0;
    const std::size_t total = static_cast<std::size_t>(sub.width) * sub.height;
    if (total == 0)
        return 0.0;
    for (int y = 0; y < sub.height; ++y) {
        const auto* row = sub.pixels + static_cast<std::ptrdiff_t>(y) * sub.stride;
        for (int x = 0; x < sub.width; ++x) {
            const std::uint32_t px = row[x];
            const std::uint8_t b = static_cast<std::uint8_t>(px & 0xFFu);
            const std::uint8_t g = static_cast<std::uint8_t>((px >> 8) & 0xFFu);
            const std::uint8_t r = static_cast<std::uint8_t>((px >> 16) & 0xFFu);
            if (r >= r_min && r <= r_max && g >= g_min && g <= g_max && b >= b_min && b <= b_max)
                ++matched;
        }
    }
    return static_cast<double>(matched) / static_cast<double>(total);
}

void apply_uid_privacy_mask(FrameBuffer& frame) {
    if (frame.empty())
        return;
    RectI uid_rect = NormBox{0.0, 0.945, 0.165, 0.055}.to_pixels(frame.width, frame.height);
    for (int y = uid_rect.y; y < uid_rect.bottom(); ++y) {
        auto* row = frame.pixels.data() + static_cast<std::size_t>(y) * frame.width;
        for (int x = uid_rect.x; x < uid_rect.right(); ++x) {
            row[x] = 0xFF161616u;
        }
    }
}

double compute_frame_luma_diff(const ImageView& a, const ImageView& b) noexcept {
    if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height)
        return 255.0;
    std::uint64_t diff_sum = 0;
    std::size_t samples = 0;
    const int step_y = std::max(1, a.height / 120);
    const int step_x = std::max(1, a.width / 160);
    for (int y = 0; y < a.height; y += step_y) {
        const auto* ra = a.pixels + static_cast<std::ptrdiff_t>(y) * a.stride;
        const auto* rb = b.pixels + static_cast<std::ptrdiff_t>(y) * b.stride;
        for (int x = 0; x < a.width; x += step_x) {
            int la = pixel_luma(ra[x]);
            int lb = pixel_luma(rb[x]);
            diff_sum += static_cast<std::uint64_t>(std::abs(la - lb));
            ++samples;
        }
    }
    return samples ? static_cast<double>(diff_sum) / samples : 0.0;
}

bool TemplateBank::init(const PakArchive& pak) {
    std::lock_guard<std::mutex> lock(mutex_);
    pak_ = &pak;
    metas_.clear();
    decoded_.clear();
    scaled_cache_.clear();
    scaled_arrows_.clear();

    if (PakView av = pak.find("vision/arrow.png"); av.valid()) {
        wic_decode_memory(av.data, av.size, arrow_);
        pak.evict_cached("vision/arrow.png");
    }

    PakView mv = pak.find("templates_meta.json");
    if (!mv.valid())
        return false;
    JsonVal root;
    const bool parsed = JsonVal::parse(mv.as_string(), root, nullptr) && root.is_object();
    pak.evict_cached("templates_meta.json");
    if (!parsed)
        return false;

    for (const auto& [k, obj] : root.as_object()) {
        TemplateMeta m;
        m.key = k;
        m.category = obj.get("category").as_string();
        m.w = static_cast<int>(obj.get("w").as_int());
        m.h = static_cast<int>(obj.get("h").as_int());
        m.ref_w = static_cast<int>(obj.get("ref_w").as_int(1920));
        m.ref_h = static_cast<int>(obj.get("ref_h").as_int(1080));
        const auto& nb = obj.get("norm_box").as_array();
        if (nb.size() >= 4) {
            m.norm_box = {nb[0].as_number(), nb[1].as_number(), nb[2].as_number(), nb[3].as_number()};
        }
        metas_[k] = std::move(m);
    }
    return true;
}

void TemplateBank::trim_cache() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    std::unordered_map<std::string, FrameBuffer>().swap(decoded_);
    std::unordered_map<std::string, FrameBuffer>().swap(scaled_cache_);
    std::unordered_map<int, FrameBuffer>().swap(scaled_arrows_);
    _heapmin();
}

std::vector<std::string> TemplateBank::names() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(metas_.size());
    for (const auto& [k, _] : metas_)
        out.push_back(k);
    std::sort(out.begin(), out.end());
    return out;
}

const TemplateMeta* TemplateBank::meta(std::string_view name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = metas_.find(std::string(name));
    return it != metas_.end() ? &it->second : nullptr;
}

const FrameBuffer* TemplateBank::arrow_image_for_width(int frame_width, int benchmark_width) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (arrow_.empty())
        return nullptr;
    if (frame_width <= 0 || benchmark_width <= 0 || frame_width == benchmark_width)
        return &arrow_;
    const double scale = static_cast<double>(frame_width) / static_cast<double>(benchmark_width);
    const int sw = std::max(4, static_cast<int>(std::llround(arrow_.width * scale)));
    const int sh = std::max(4, static_cast<int>(std::llround(arrow_.height * scale)));
    if (sw == arrow_.width && sh == arrow_.height)
        return &arrow_;
    const int key = (sw << 16) | (sh & 0xFFFF);
    if (scaled_arrows_.size() >= 12)
        scaled_arrows_.clear();
    auto it = scaled_arrows_.find(key);
    if (it == scaled_arrows_.end())
        it = scaled_arrows_.emplace(key, resize_rgb_bilinear_alpha_nearest(arrow_.view(), sw, sh)).first;
    return &it->second;
}

const FrameBuffer* TemplateBank::get_image(std::string_view name) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string key(name);
    auto it = decoded_.find(key);
    if (it != decoded_.end())
        return &it->second;
    if (!pak_)
        return nullptr;

    if (decoded_.size() >= 64) {
        decoded_.clear();
        scaled_cache_.clear();
    }

    const std::string vpath = "templates/" + key + ".png";
    PakView pv = pak_->find(vpath);
    if (!pv.valid())
        return nullptr;

    FrameBuffer fb;
    if (pv.size == 12 && std::memcmp(pv.data, "OFS1", 4) == 0) {
        std::uint32_t slice_off = 0, slice_len = 0;
        std::memcpy(&slice_off, pv.data + 4, 4);
        std::memcpy(&slice_len, pv.data + 8, 4);
        PakView sv = pak_->find("templates/solid.oeft");
        if (!sv.valid() || sv.size <= 9 || std::memcmp(sv.data, "OEFT", 4) != 0)
            return nullptr;
        std::uint32_t raw_total = 0;
        std::memcpy(&raw_total, sv.data + 4, 4);
        const std::uint8_t prop0 = sv.data[8];
        const std::size_t need = static_cast<std::size_t>(slice_off) + slice_len;
        if (slice_len < 5 || need > raw_total || raw_total > 64u * 1024u * 1024u)
            return nullptr;
        std::vector<std::uint8_t> solid_prefix;
        if (!lzma1_decompress(prop0, sv.data + 9, sv.size - 9, solid_prefix, need) || solid_prefix.size() < need)
            return nullptr;
        if (!decode_oeft_record(solid_prefix.data() + slice_off, slice_len, fb))
            return nullptr;
    } else {
        const bool ok = wic_decode_memory(pv.data, pv.size, fb);
        pak_->evict_cached(vpath);
        if (!ok)
            return nullptr;
    }
    return &decoded_.emplace(std::move(key), std::move(fb)).first->second;
}

MatchHit TemplateBank::find_one(const ImageView& frame, std::string_view template_name, double threshold,
                                bool use_default_roi, int roi_pad) {
    MatchHit best;
    if (!frame.valid())
        return best;

    std::vector<std::string> candidates;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string base(template_name);
        if (metas_.contains(base))
            candidates.push_back(base);
        for (int v = 2; v <= 8; ++v) {
            std::string vk = base + "__v" + std::to_string(v);
            if (metas_.contains(vk))
                candidates.push_back(std::move(vk));
            else
                break;
        }
    }

    for (const auto& key : candidates) {
        const TemplateMeta* m = meta(key);
        const FrameBuffer* raw_tpl = get_image(key);
        if (!m || !raw_tpl || raw_tpl->empty())
            continue;

        ImageView needle_view = raw_tpl->view();
        if (frame.width != m->ref_w && m->ref_w > 0) {
            const double scale = static_cast<double>(frame.width) / m->ref_w;
            int sw = std::max(4, static_cast<int>(std::llround(raw_tpl->width * scale)));
            int sh = std::max(4, static_cast<int>(std::llround(raw_tpl->height * scale)));
            std::string skey = key + "@" + std::to_string(sw) + "x" + std::to_string(sh);
            std::lock_guard<std::mutex> lock(mutex_);
            if (scaled_cache_.size() >= 64)
                scaled_cache_.clear();
            auto sit = scaled_cache_.find(skey);
            if (sit == scaled_cache_.end()) {
                sit = scaled_cache_.emplace(std::move(skey), resize_bilinear(raw_tpl->view(), sw, sh)).first;
            }
            needle_view = sit->second.view();
        }

        RectI roi{};
        if (use_default_roi) {
            int scaled_pad = std::max(16, static_cast<int>(std::llround(roi_pad * (static_cast<double>(frame.width) / 1920.0))));
            roi = m->norm_box.to_pixels(frame.width, frame.height, scaled_pad);
        }

        MatchHit hit = match_template_zncc_avx2(frame, needle_view, threshold, roi);
        hit.name = m->category;
        if (hit.score > best.score)
            best = std::move(hit);
        if (best.found)
            break;
    }
    return best;
}


MatchHit TemplateBank::find_in_roi(const ImageView& frame, std::string_view template_name, RectI custom_roi,
                                   double threshold) {
    MatchHit best;
    if (!frame.valid())
        return best;

    std::vector<std::string> candidates;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string base(template_name);
        if (metas_.contains(base))
            candidates.push_back(base);
        for (int v = 2; v <= 8; ++v) {
            std::string vk = base + "__v" + std::to_string(v);
            if (metas_.contains(vk))
                candidates.push_back(std::move(vk));
            else
                break;
        }
    }

    for (const auto& key : candidates) {
        const TemplateMeta* m = meta(key);
        const FrameBuffer* raw_tpl = get_image(key);
        if (!m || !raw_tpl || raw_tpl->empty())
            continue;

        ImageView needle_view = raw_tpl->view();
        if (frame.width != m->ref_w && m->ref_w > 0) {
            const double scale = static_cast<double>(frame.width) / m->ref_w;
            int sw = std::max(4, static_cast<int>(std::llround(raw_tpl->width * scale)));
            int sh = std::max(4, static_cast<int>(std::llround(raw_tpl->height * scale)));
            std::string skey = key + "@" + std::to_string(sw) + "x" + std::to_string(sh);
            std::lock_guard<std::mutex> lock(mutex_);
            if (scaled_cache_.size() >= 64)
                scaled_cache_.clear();
            auto sit = scaled_cache_.find(skey);
            if (sit == scaled_cache_.end())
                sit = scaled_cache_.emplace(std::move(skey), resize_bilinear(raw_tpl->view(), sw, sh)).first;
            needle_view = sit->second.view();
        }

        MatchHit hit = match_template_zncc_avx2(frame, needle_view, threshold, custom_roi);
        hit.name = m->category;
        if (hit.score > best.score)
            best = std::move(hit);
        if (best.found)
            break;
    }
    return best;
}

std::vector<MatchHit> TemplateBank::find_all(const ImageView& frame, std::string_view template_name,
                                             RectI custom_roi, double threshold, int max_hits) {
    std::vector<MatchHit> results;
    if (!frame.valid() || max_hits <= 0)
        return results;

    ImageView sub = custom_roi.empty() ? frame : frame.subview(custom_roi);
    if (!sub.valid())
        return results;
    const int base_x = custom_roi.empty() ? 0 : std::clamp(custom_roi.x, 0, frame.width);
    const int base_y = custom_roi.empty() ? 0 : std::clamp(custom_roi.y, 0, frame.height);

    std::vector<float> hay_luma(static_cast<std::size_t>(sub.width) * sub.height);
    for (int y = 0; y < sub.height; ++y) {
        const auto* srow = sub.pixels + static_cast<std::ptrdiff_t>(y) * sub.stride;
        float* drow = hay_luma.data() + static_cast<std::size_t>(y) * sub.width;
        for (int x = 0; x < sub.width; ++x)
            drow[x] = static_cast<float>(pixel_luma(srow[x]));
    }

    std::vector<std::string> candidates;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string base(template_name);
        if (metas_.contains(base))
            candidates.push_back(base);
        for (int v = 2; v <= 8; ++v) {
            std::string vk = base + "__v" + std::to_string(v);
            if (metas_.contains(vk))
                candidates.push_back(std::move(vk));
            else
                break;
        }
    }

    std::vector<MatchHit> raw_peaks;
    for (const auto& key : candidates) {
        const TemplateMeta* m = meta(key);
        const FrameBuffer* raw_tpl = get_image(key);
        if (!m || !raw_tpl || raw_tpl->empty())
            continue;

        ImageView needle_view = raw_tpl->view();
        if (frame.width != m->ref_w && m->ref_w > 0) {
            const double scale = static_cast<double>(frame.width) / m->ref_w;
            int sw = std::max(4, static_cast<int>(std::llround(raw_tpl->width * scale)));
            int sh = std::max(4, static_cast<int>(std::llround(raw_tpl->height * scale)));
            std::string skey = key + "@" + std::to_string(sw) + "x" + std::to_string(sh);
            std::lock_guard<std::mutex> lock(mutex_);
            if (scaled_cache_.size() >= 64)
                scaled_cache_.clear();
            auto sit = scaled_cache_.find(skey);
            if (sit == scaled_cache_.end())
                sit = scaled_cache_.emplace(std::move(skey), resize_bilinear(raw_tpl->view(), sw, sh)).first;
            needle_view = sit->second.view();
        }

        if (sub.width < needle_view.width || sub.height < needle_view.height)
            continue;
        PreparedNeedle pn = prepare_needle(needle_view);
        if (pn.norm <= 1e-5f)
            continue;

        const int max_x = sub.width - needle_view.width;
        const int max_y = sub.height - needle_view.height;
        const int step = (max_x * max_y > 4096 && needle_view.width >= 12 && needle_view.height >= 12) ? 2 : 1;

        for (int y = 0; y <= max_y; y += step) {
            for (int x = 0; x <= max_x; x += step) {
                double sc = zncc_at_avx2(hay_luma.data(), sub.width, x, y, pn);
                if (sc >= threshold - (step > 1 ? 0.06 : 0.0)) {
                    int bx = x, by = y;
                    double bsc = sc;
                    if (step > 1) {
                        for (int ry = std::max(0, y - 1); ry <= std::min(max_y, y + 1); ++ry) {
                            for (int rx = std::max(0, x - 1); rx <= std::min(max_x, x + 1); ++rx) {
                                double rsc = zncc_at_avx2(hay_luma.data(), sub.width, rx, ry, pn);
                                if (rsc > bsc) { bsc = rsc; bx = rx; by = ry; }
                            }
                        }
                    }
                    if (bsc >= threshold) {
                        raw_peaks.push_back({true, m->category,
                                             {base_x + bx, base_y + by, needle_view.width, needle_view.height},
                                             bsc});
                    }
                }
            }
        }
    }

    // Greedy Non-Maximum Suppression (highest ZNCC score first)
    std::sort(raw_peaks.begin(), raw_peaks.end(), [](const MatchHit& a, const MatchHit& b) {
        return a.score > b.score;
    });
    for (const auto& cand : raw_peaks) {
        if (static_cast<int>(results.size()) >= max_hits)
            break;
        bool overlaps = false;
        for (const auto& kept : results) {
            int dx = std::abs(cand.box.cx() - kept.box.cx());
            int dy = std::abs(cand.box.cy() - kept.box.cy());
            int rx = std::max(6, (cand.box.w + kept.box.w) / 3);
            int ry = std::max(6, (cand.box.h + kept.box.h) / 3);
            if (dx < rx && dy < ry) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps)
            results.push_back(cand);
    }

    std::sort(results.begin(), results.end(), [](const MatchHit& a, const MatchHit& b) {
        int tol = std::max(8, std::min(a.box.h, b.box.h) / 2);
        if (std::abs(a.box.y - b.box.y) > tol)
            return a.box.y < b.box.y;
        return a.box.x < b.box.x;
    });
    return results;
}

} // namespace okef
