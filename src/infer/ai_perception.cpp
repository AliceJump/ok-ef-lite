#include "ai_perception.h"
#include "../core/json_val.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace okef {

namespace {

struct Pt2 {
    double x{0.0};
    double y{0.0};
};

struct QuadBox {
    std::array<Pt2, 4> corners{};
    RectI bounds{};
};

std::uint32_t sample_bilinear_bgra(const ImageView& im, double x, double y) noexcept {
    x = std::clamp(x, 0.0, static_cast<double>(im.width - 1));
    y = std::clamp(y, 0.0, static_cast<double>(im.height - 1));
    const int ix = static_cast<int>(x), iy = static_cast<int>(y);
    const int nx = std::min(ix + 1, im.width - 1), ny = std::min(iy + 1, im.height - 1);
    const double fx = x - ix, fy = y - iy;
    const std::uint32_t a = im.pixels[static_cast<std::ptrdiff_t>(iy) * im.stride + ix];
    const std::uint32_t b = im.pixels[static_cast<std::ptrdiff_t>(iy) * im.stride + nx];
    const std::uint32_t c = im.pixels[static_cast<std::ptrdiff_t>(ny) * im.stride + ix];
    const std::uint32_t d = im.pixels[static_cast<std::ptrdiff_t>(ny) * im.stride + nx];
    std::uint32_t res = 0xFF000000u;
    for (int s : {0, 8, 16}) {
        const double top = ((a >> s) & 255u) * (1.0 - fx) + ((b >> s) & 255u) * fx;
        const double bot = ((c >> s) & 255u) * (1.0 - fx) + ((d >> s) & 255u) * fx;
        res |= static_cast<unsigned>(std::clamp(std::nearbyint(top * (1.0 - fy) + bot * fy), 0.0, 255.0)) << s;
    }
    return res;
}

double cross_turn(Pt2 a, Pt2 b, Pt2 c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

std::vector<Pt2> convex_hull(std::vector<Pt2>& pts) {
    if (pts.size() < 3)
        return pts;
    std::sort(pts.begin(), pts.end(), [](Pt2 a, Pt2 b) { return a.x == b.x ? a.y < b.y : a.x < b.x; });
    std::vector<Pt2> out;
    for (auto p : pts) {
        while (out.size() >= 2 && cross_turn(out[out.size() - 2], out.back(), p) <= 0.0)
            out.pop_back();
        out.push_back(p);
    }
    const std::size_t lower = out.size();
    for (std::size_t i = pts.size() - 1; i-- > 0;) {
        auto p = pts[i];
        while (out.size() > lower && cross_turn(out[out.size() - 2], out.back(), p) <= 0.0)
            out.pop_back();
        out.push_back(p);
    }
    out.pop_back();
    return out;
}

struct OrientedRect {
    double ux{1.0}, uy{0.0};
    double uMin{0.0}, uMax{0.0}, vMin{0.0}, vMax{0.0};
    std::array<Pt2, 4> corners(double expand) const noexcept {
        const double l = uMin - expand, r = uMax + expand, t = vMin - expand, b = vMax + expand;
        auto proj = [this](double u, double v) { return Pt2{ux * u - uy * v, uy * u + ux * v}; };
        return {proj(l, t), proj(r, t), proj(r, b), proj(l, b)};
    }
};

OrientedRect min_area_rect(const std::vector<Pt2>& contour) {
    OrientedRect best{};
    double best_area = 1e30;
    for (std::size_t i = 0; i < contour.size(); ++i) {
        Pt2 a = contour[i], b = contour[(i + 1) % contour.size()];
        double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        if (len <= 1e-9)
            continue;
        OrientedRect box{dx / len, dy / len, 1e30, -1e30, 1e30, -1e30};
        for (auto p : contour) {
            double u = p.x * box.ux + p.y * box.uy;
            double v = -p.x * box.uy + p.y * box.ux;
            box.uMin = std::min(box.uMin, u);
            box.uMax = std::max(box.uMax, u);
            box.vMin = std::min(box.vMin, v);
            box.vMax = std::max(box.vMax, v);
        }
        double area = (box.uMax - box.uMin) * (box.vMax - box.vMin);
        if (area < best_area) {
            best_area = area;
            best = box;
        }
    }
    return best;
}

RectI quad_bounds(const std::array<Pt2, 4>& pts) noexcept {
    double l = pts[0].x, r = l, t = pts[0].y, b = t;
    for (auto p : pts) {
        l = std::min(l, p.x); r = std::max(r, p.x);
        t = std::min(t, p.y); b = std::max(b, p.y);
    }
    int x = static_cast<int>(std::floor(l)), y = static_cast<int>(std::floor(t));
    return {x, y, static_cast<int>(std::ceil(r)) - x + 1, static_cast<int>(std::ceil(b)) - y + 1};
}

std::vector<QuadBox> extract_dbnet_boxes(const float* scores, int w, int h, int srcW, int srcH) {
    std::vector<QuadBox> out;
    if (!scores || w <= 0 || h <= 0)
        return out;
    std::vector<std::uint8_t> active(static_cast<std::size_t>(w) * h);
    for (int i = 0; i < w * h; ++i)
        active[i] = scores[i] > 0.30f ? 1 : 0;

    std::vector<int> q;
    std::vector<Pt2> outline;
    for (int idx = 0; idx < w * h; ++idx) {
        if (!active[idx])
            continue;
        active[idx] = 0;
        q.clear();
        q.push_back(idx);
        outline.clear();
        double score_sum = 0.0;
        for (std::size_t qi = 0; qi < q.size(); ++qi) {
            int pos = q[qi], x = pos % w, y = pos / w;
            score_sum += scores[pos];
            bool edge = false;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    int xx = x + dx, yy = y + dy;
                    if (xx < 0 || yy < 0 || xx >= w || yy >= h || scores[yy * w + xx] <= 0.30f) {
                        edge = true;
                        continue;
                    }
                    if (active[yy * w + xx]) {
                        active[yy * w + xx] = 0;
                        q.push_back(yy * w + xx);
                    }
                }
            }
            if (edge)
                outline.push_back({static_cast<double>(x), static_cast<double>(y)});
        }
        if (outline.size() < 4 || q.empty() || (score_sum / q.size()) < 0.48)
            continue;
        auto hull = convex_hull(outline);
        auto obox = min_area_rect(hull);
        double sA = obox.uMax - obox.uMin, sB = obox.vMax - obox.vMin;
        if (std::min(sA, sB) < 3.0)
            continue;
        double expand = sA * sB * 1.6 / (2.0 * (sA + sB));
        auto pts = obox.corners(expand);
        for (auto& p : pts) {
            p.x = std::clamp(std::nearbyint(p.x / w * srcW), 0.0, static_cast<double>(srcW - 1));
            p.y = std::clamp(std::nearbyint(p.y / h * srcH), 0.0, static_cast<double>(srcH - 1));
        }
        auto top_left = std::min_element(pts.begin(), pts.end(), [](Pt2 a, Pt2 b) { return a.x + a.y < b.x + b.y; });
        std::rotate(pts.begin(), top_left, pts.end());
        if (std::hypot(pts[1].x - pts[0].x, pts[1].y - pts[0].y) <= 3.0 ||
            std::hypot(pts[3].x - pts[0].x, pts[3].y - pts[0].y) <= 3.0)
            continue;
        out.push_back({pts, quad_bounds(pts)});
        if (out.size() >= 256)
            break;
    }
    std::stable_sort(out.begin(), out.end(), [](const QuadBox& a, const QuadBox& b) {
        return std::abs(a.corners[0].y - b.corners[0].y) < 10.0 ? (a.corners[0].x < b.corners[0].x)
                                                                : (a.corners[0].y < b.corners[0].y);
    });
    return out;
}

float box_iou(const RectI& a, const RectI& b) noexcept {
    int ix0 = std::max(a.x, b.x), iy0 = std::max(a.y, b.y);
    int ix1 = std::min(a.right(), b.right()), iy1 = std::min(a.bottom(), b.bottom());
    int iw = std::max(0, ix1 - ix0), ih = std::max(0, iy1 - iy0);
    float inter = static_cast<float>(iw) * ih;
    float uni = static_cast<float>(a.w) * a.h + static_cast<float>(b.w) * b.h - inter;
    return uni > 0.f ? inter / uni : 0.f;
}

void parse_dict_lines(std::string_view sv, std::vector<std::string>& out) {
    out.clear();
    out.reserve(16400);
    out.emplace_back(""); // CTC blank = 0
    std::size_t pos = 0;
    while (pos < sv.size()) {
        const std::size_t nl = sv.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? sv.substr(pos) : sv.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        out.emplace_back(line);
        if (nl == std::string_view::npos)
            break;
        pos = nl + 1;
    }
    out.emplace_back(" ");
}

} // namespace

bool OcrEngine::configure(const std::filesystem::path& models_dir, const PakArchive* pak) {
    std::lock_guard<std::mutex> lock(mutex_);
    models_dir_ = models_dir;
    pak_ = pak;
    text_fixes_.clear();
    if (pak_) {
        if (PakView fv = pak_->find("ocr/ocr_text_fix.json"); fv.valid()) {
            JsonVal j = JsonVal::parse_or_null(fv.as_string());
            if (j.is_object()) {
                for (const auto& [wrong_txt, right_val] : j.as_object()) {
                    if (right_val.is_string() && !wrong_txt.empty())
                        text_fixes_.emplace_back(wrong_txt, right_val.as_string());
                }
            }
            pak_->evict_cached("ocr/ocr_text_fix.json");
        }
    }
    return true;
}

bool OcrEngine::ensure_loaded(std::string* error_out) {
    if (det_.is_loaded() && rec_.is_loaded() && dict_.size() > 3)
        return true;

    if (!det_.load_file(models_dir_ / "det.oknn", error_out))
        return false;
    if (!rec_.load_file(models_dir_ / "rec.oknn", error_out)) {
        det_.unload();
        return false;
    }

    bool dict_ok = false;
    if (pak_) {
        if (PakView dv = pak_->find("ocr/ppocrv6_dict.txt"); dv.valid()) {
            parse_dict_lines(dv.as_string(), dict_);
            pak_->evict_cached("ocr/ppocrv6_dict.txt");
            dict_ok = (dict_.size() > 3);
        }
    }
    if (!dict_ok) {
        std::string raw_dict;
        if (!read_file_bytes(models_dir_ / "ppocrv6_dict.txt", raw_dict)) {
            if (error_out) *error_out = "Missing ppocrv6_dict.txt";
            det_.unload();
            rec_.unload();
            return false;
        }
        parse_dict_lines(raw_dict, dict_);
    }

    last_used_ = std::chrono::steady_clock::now();
    return dict_.size() > 3;
}

void OcrEngine::unload() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    det_.unload();
    rec_.unload();
    std::vector<std::string>().swap(dict_);
}

void OcrEngine::unload_if_idle(std::chrono::seconds max_idle) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (det_.is_loaded() && (std::chrono::steady_clock::now() - last_used_) > max_idle) {
        det_.unload();
        rec_.unload();
        std::vector<std::string>().swap(dict_);
    }
}

bool OcrEngine::is_loaded() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return det_.is_loaded() && rec_.is_loaded();
}

std::string OcrEngine::apply_text_fixes(std::string text) const {
    for (const auto& [bad, good] : text_fixes_) {
        std::size_t pos = 0;
        while ((pos = text.find(bad, pos)) != std::string::npos) {
            text.replace(pos, bad.size(), good);
            pos += good.size();
        }
    }
    return text;
}

OcrBoxLine OcrEngine::recognize_single_line(const ImageView& line_crop, std::string* error_out) {
    OcrBoxLine res;
    if (!line_crop.valid())
        return res;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_loaded(error_out))
        return res;
    last_used_ = std::chrono::steady_clock::now();

    const int h = 48;
    const int actualW = std::max(8, static_cast<int>(std::ceil(h * static_cast<double>(line_crop.width) / std::max(1, line_crop.height))));
    const int w = std::clamp(std::max(320, actualW), 320, 4096);
    std::vector<float> nchw(static_cast<std::size_t>(3) * h * w, 0.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < std::min(w, actualW); ++x) {
            double sx = (x + 0.5) * line_crop.width / actualW - 0.5;
            double sy = (y + 0.5) * line_crop.height / h - 0.5;
            std::uint32_t px = sample_bilinear_bgra(line_crop, sx, sy);
            for (int c = 0; c < 3; ++c) {
                nchw[(static_cast<std::size_t>(c) * h + y) * w + x] =
                    static_cast<float>(((px >> (c * 8)) & 255u) / 127.5 - 1.0);
            }
        }
    }
    OknnOutput out;
    const bool ok = rec_.run(nchw.data(), 1, 3, h, w, out, nullptr, error_out);
    std::vector<float>().swap(nchw);
    if (!ok)
        return res;
    if (out.dims.size() != 3 || out.dims[0] != 1 || out.dims[2] != static_cast<std::int64_t>(dict_.size()))
        return res;

    const std::size_t classes = dict_.size();
    std::size_t prev = 0, chars = 0;
    double conf_sum = 0.0;
    for (std::int64_t t = 0; t < out.dims[1]; ++t) {
        const float* row = out.data.data() + static_cast<std::size_t>(t) * classes;
        const float* best = std::max_element(row, row + classes);
        const std::size_t id = static_cast<std::size_t>(best - row);
        if (id != 0 && id != prev) {
            res.text += dict_[id];
            conf_sum += *best;
            ++chars;
        }
        prev = id;
    }
    res.confidence = chars > 0 ? conf_sum / chars : 0.0;
    res.text = apply_text_fixes(std::move(res.text));
    res.box = {0, 0, line_crop.width, line_crop.height};
    return res;
}

std::vector<OcrBoxLine> OcrEngine::recognize(const ImageView& img, RectI roi, double min_conf, std::string* error_out) {
    std::vector<OcrBoxLine> lines;
    if (!img.valid())
        return lines;
    ImageView sub = roi.empty() ? img : img.subview(roi);
    const int off_x = roi.empty() ? 0 : std::clamp(roi.x, 0, img.width);
    const int off_y = roi.empty() ? 0 : std::clamp(roi.y, 0, img.height);
    if (!sub.valid())
        return lines;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_loaded(error_out))
        return lines;
    last_used_ = std::chrono::steady_clock::now();

    const int sw = sub.width, sh = sub.height;
    const double scale = std::min(1.0, 960.0 / std::max(sw, sh));
    const int dw = std::max(32, static_cast<int>(std::nearbyint(static_cast<int>(sw * scale) / 32.0)) * 32);
    const int dh = std::max(32, static_cast<int>(std::nearbyint(static_cast<int>(sh * scale) / 32.0)) * 32);

    std::vector<float> det_in(static_cast<std::size_t>(3) * dh * dw);
    constexpr double kMeans[3] = {0.485, 0.456, 0.406};
    constexpr double kStds[3] = {0.229, 0.224, 0.225};
    for (int y = 0; y < dh; ++y) {
        for (int x = 0; x < dw; ++x) {
            std::uint32_t px = sample_bilinear_bgra(sub, (x + 0.5) * sw / dw - 0.5, (y + 0.5) * sh / dh - 0.5);
            for (int c = 0; c < 3; ++c) {
                det_in[(static_cast<std::size_t>(c) * dh + y) * dw + x] =
                    static_cast<float>((((px >> (8 * c)) & 255u) / 255.0 - kMeans[c]) / kStds[c]);
            }
        }
    }

    OknnOutput det_out;
    const bool det_ok = det_.run(det_in.data(), 1, 3, dh, dw, det_out, nullptr, error_out);
    std::vector<float>().swap(det_in);
    if (!det_ok)
        return lines;
    if (det_out.dims.size() != 4 || det_out.dims[0] != 1 || det_out.dims[1] != 1)
        return lines;

    auto boxes = extract_dbnet_boxes(det_out.data.data(), static_cast<int>(det_out.dims[3]),
                                     static_cast<int>(det_out.dims[2]), sw, sh);
    std::vector<float>().swap(det_out.data);
    const std::size_t classes = dict_.size();

    for (const auto& qb : boxes) {
        const auto& p = qb.corners;
        auto dist = [](Pt2 a, Pt2 b) { return std::hypot(a.x - b.x, a.y - b.y); };
        const int cropW = std::max(1, static_cast<int>(std::max(dist(p[0], p[1]), dist(p[2], p[3]))));
        const int cropH = std::max(1, static_cast<int>(std::max(dist(p[0], p[3]), dist(p[1], p[2]))));
        const bool vertical = cropH >= 1.5 * cropW;
        const int h = 48;
        const int actualW = static_cast<int>(std::ceil(h * (vertical ? double(cropH) / cropW : double(cropW) / cropH)));
        const int w = std::max(320, actualW);
        if (w > 4096)
            continue;

        std::vector<float> rec_in(static_cast<std::size_t>(3) * h * w, 0.0f);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < actualW; ++x) {
                const double u = vertical ? 1.0 - (y + 0.5) / h : (x + 0.5) / actualW;
                const double v = vertical ? (x + 0.5) / actualW : (y + 0.5) / h;
                auto blend = [&](double a, double b, double c, double d) {
                    return (a * (1.0 - u) + b * u) * (1.0 - v) + (d * (1.0 - u) + c * u) * v;
                };
                std::uint32_t px = sample_bilinear_bgra(sub, blend(p[0].x, p[1].x, p[2].x, p[3].x),
                                                        blend(p[0].y, p[1].y, p[2].y, p[3].y));
                for (int c = 0; c < 3; ++c)
                    rec_in[(static_cast<std::size_t>(c) * h + y) * w + x] =
                        static_cast<float>(((px >> (c * 8)) & 255u) / 127.5 - 1.0);
            }
        }

        OknnOutput rec_out;
        const bool rec_ok = rec_.run(rec_in.data(), 1, 3, h, w, rec_out, nullptr, error_out);
        std::vector<float>().swap(rec_in);
        if (!rec_ok)
            continue;
        if (rec_out.dims.size() != 3 || rec_out.dims[2] != static_cast<std::int64_t>(classes))
            continue;

        std::string txt;
        std::size_t prev = 0, chars = 0;
        double conf_sum = 0.0;
        for (std::int64_t t = 0; t < rec_out.dims[1]; ++t) {
            const float* row = rec_out.data.data() + static_cast<std::size_t>(t) * classes;
            const float* best = std::max_element(row, row + classes);
            const std::size_t id = static_cast<std::size_t>(best - row);
            if (id != 0 && id != prev) {
                txt += dict_[id];
                conf_sum += *best;
                ++chars;
            }
            prev = id;
        }
        double conf = chars > 0 ? conf_sum / chars : 0.0;
        if (!txt.empty() && conf >= min_conf) {
            RectI abs_b{off_x + qb.bounds.x, off_y + qb.bounds.y, qb.bounds.w, qb.bounds.h};
            lines.push_back({apply_text_fixes(std::move(txt)), conf, abs_b});
        }
    }
    return lines;
}

bool YoloDetector::configure(const std::filesystem::path& models_dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    model_path_ = models_dir / "battle_end.oknn";
    return true;
}

bool YoloDetector::ensure_loaded(std::string* error_out) {
    if (model_.is_loaded())
        return true;
    bool ok = model_.load_file(model_path_, error_out);
    if (ok)
        last_used_ = std::chrono::steady_clock::now();
    return ok;
}

void YoloDetector::unload() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    model_.unload();
}

void YoloDetector::unload_if_idle(std::chrono::seconds max_idle) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    if (model_.is_loaded() && (std::chrono::steady_clock::now() - last_used_) > max_idle)
        model_.unload();
}

bool YoloDetector::is_loaded() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return model_.is_loaded();
}

std::vector<YoloDetection> YoloDetector::detect(const ImageView& frame, float conf_thresh, float iou_thresh,
                                                std::string* error_out) {
    std::vector<YoloDetection> result;
    if (!frame.valid())
        return result;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!ensure_loaded(error_out))
        return result;
    last_used_ = std::chrono::steady_clock::now();

    constexpr int kSize = 640;
    const double r = std::min(static_cast<double>(kSize) / frame.width, static_cast<double>(kSize) / frame.height);
    const int new_w = std::max(1, static_cast<int>(std::llround(frame.width * r)));
    const int new_h = std::max(1, static_cast<int>(std::llround(frame.height * r)));
    const int pad_x = (kSize - new_w) / 2;
    const int pad_y = (kSize - new_h) / 2;

    constexpr float kPadVal = 114.0f / 255.0f;
    std::vector<float> input(static_cast<std::size_t>(3) * kSize * kSize, kPadVal);
    float* chR = input.data();
    float* chG = input.data() + static_cast<std::size_t>(kSize) * kSize;
    float* chB = input.data() + static_cast<std::size_t>(2) * kSize * kSize;

    for (int y = 0; y < new_h; ++y) {
        const double sy = (y + 0.5) * frame.height / new_h - 0.5;
        const int dy = pad_y + y;
        for (int x = 0; x < new_w; ++x) {
            const double sx = (x + 0.5) * frame.width / new_w - 0.5;
            const int dx = pad_x + x;
            const std::uint32_t px = sample_bilinear_bgra(frame, sx, sy);
            const std::size_t off = static_cast<std::size_t>(dy) * kSize + dx;
            chR[off] = static_cast<float>((px >> 16) & 0xFFu) * (1.0f / 255.0f);
            chG[off] = static_cast<float>((px >> 8) & 0xFFu) * (1.0f / 255.0f);
            chB[off] = static_cast<float>(px & 0xFFu) * (1.0f / 255.0f);
        }
    }

    OknnOutput out;
    const bool ok = model_.run(input.data(), 1, 3, kSize, kSize, out, nullptr, error_out);
    std::vector<float>().swap(input);
    if (!ok)
        return result;
    if (out.dims.size() != 3 || out.dims[0] != 1 || out.dims[1] < 5 || out.dims[2] <= 0)
        return result;

    const int num_classes = static_cast<int>(out.dims[1]) - 4;
    const int num_anchors = static_cast<int>(out.dims[2]);
    const float* cx_row = out.data.data();
    const float* cy_row = out.data.data() + num_anchors;
    const float* w_row = out.data.data() + 2 * num_anchors;
    const float* h_row = out.data.data() + 3 * num_anchors;

    std::vector<YoloDetection> cands;
    for (int a = 0; a < num_anchors; ++a) {
        int best_cls = 0;
        float best_conf = 0.0f;
        for (int c = 0; c < num_classes; ++c) {
            float sc = out.data[(4 + c) * num_anchors + a];
            if (sc > best_conf) {
                best_conf = sc;
                best_cls = c;
            }
        }
        if (best_conf < conf_thresh)
            continue;
        const double cx = (cx_row[a] - pad_x) / r;
        const double cy = (cy_row[a] - pad_y) / r;
        const double bw = w_row[a] / r;
        const double bh = h_row[a] / r;
        int x0 = std::clamp(static_cast<int>(std::llround(cx - bw * 0.5)), 0, frame.width - 1);
        int y0 = std::clamp(static_cast<int>(std::llround(cy - bh * 0.5)), 0, frame.height - 1);
        int x1 = std::clamp(static_cast<int>(std::llround(cx + bw * 0.5)), x0 + 1, frame.width);
        int y1 = std::clamp(static_cast<int>(std::llround(cy + bh * 0.5)), y0 + 1, frame.height);
        cands.push_back({best_cls, best_cls == 0 ? "battle_end" : ("cls_" + std::to_string(best_cls)), best_conf,
                         RectI{x0, y0, x1 - x0, y1 - y0}});
    }

    std::sort(cands.begin(), cands.end(), [](const YoloDetection& a, const YoloDetection& b) {
        return a.confidence > b.confidence;
    });

    std::vector<bool> suppressed(cands.size(), false);
    for (std::size_t i = 0; i < cands.size(); ++i) {
        if (suppressed[i])
            continue;
        result.push_back(cands[i]);
        for (std::size_t j = i + 1; j < cands.size(); ++j) {
            if (!suppressed[j] && cands[i].class_id == cands[j].class_id &&
                box_iou(cands[i].box, cands[j].box) > iou_thresh) {
                suppressed[j] = true;
            }
        }
    }
    return result;
}

} // namespace okef
