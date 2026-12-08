#pragma once

#include "../core/json_val.h"
#include "../core/pak_archive.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace okef {

struct RectI {
    int x{0};
    int y{0};
    int w{0};
    int h{0};

    bool empty() const noexcept { return w <= 0 || h <= 0; }
    int right() const noexcept { return x + w; }
    int bottom() const noexcept { return y + h; }
    int cx() const noexcept { return x + w / 2; }
    int cy() const noexcept { return y + h / 2; }
};

struct NormBox {
    double x{0.0};
    double y{0.0};
    double w{1.0};
    double h{1.0};

    RectI to_pixels(int fw, int fh, int pad_px = 0) const noexcept;
};

struct ImageView {
    const std::uint32_t* pixels{nullptr}; // BGRA32 (0xAARRGGBB in little-endian)
    int width{0};
    int height{0};
    int stride{0}; // in pixels

    bool valid() const noexcept { return pixels != nullptr && width > 0 && height > 0 && stride >= width; }
    ImageView subview(RectI r) const noexcept;
};

struct FrameBuffer {
    int width{0};
    int height{0};
    std::vector<std::uint32_t> pixels; // BGRA32

    bool empty() const noexcept { return width <= 0 || height <= 0 || pixels.size() < static_cast<std::size_t>(width) * height; }
    void allocate(int w, int h, std::uint32_t fill = 0xFF000000u);
    ImageView view() const noexcept { return {pixels.empty() ? nullptr : pixels.data(), width, height, width}; }
};

struct MatchHit {
    bool found{false};
    std::string name;
    RectI box;
    double score{0.0};
};

struct ArrowHeadingResult {
    bool valid{false};
    double angle_deg{0.0};
    double score{0.0};
};

struct CombatHudSnapshot {
    double skill_points{0.0};
    bool link_ready{false};
    bool ult_ready[4]{false, false, false, false};
    bool pulse_active{false};
    double enemy_hp_ratio{0.0};
    double enemy_stagger_ratio{0.0};
    int active_operator_slot{1};
};

// Win32 WIC PNG/JPEG codecs (zero external libraries)
bool wic_decode_memory(const void* data, std::size_t size, FrameBuffer& out);
bool wic_encode_png_file(const ImageView& img, const std::filesystem::path& path);
bool wic_encode_png_memory(const ImageView& img, std::vector<std::uint8_t>& out);

// Image processing & AVX2 ZNCC matching
FrameBuffer resize_bilinear(const ImageView& src, int dst_w, int dst_h);
FrameBuffer resize_rgb_bilinear_alpha_nearest(const ImageView& src, int dst_w, int dst_h);
FrameBuffer rotate_arrow_template(const ImageView& src, double angle_deg);
MatchHit match_template_zncc_avx2(const ImageView& haystack, const ImageView& needle, double threshold = 0.75,
                                  RectI roi = {});
ArrowHeadingResult detect_arrow_heading(const ImageView& minimap_center, const ImageView& arrow_tpl,
                                        double min_score = 0.60);

// Game HUD & Privacy functions
CombatHudSnapshot analyze_combat_hud(const ImageView& frame);
void apply_uid_privacy_mask(FrameBuffer& frame);
double calculate_color_percentage(const ImageView& frame, RectI roi,
                                  std::uint8_t r_min, std::uint8_t r_max,
                                  std::uint8_t g_min, std::uint8_t g_max,
                                  std::uint8_t b_min, std::uint8_t b_max) noexcept;
double compute_frame_luma_diff(const ImageView& a, const ImageView& b) noexcept;

struct TemplateMeta {
    std::string key;
    std::string category;
    int w{0}, h{0};
    int ref_w{1920}, ref_h{1080};
    NormBox norm_box{};
};

class TemplateBank {
public:
    bool init(const PakArchive& pak);
    void trim_cache() noexcept;

    std::vector<std::string> names() const;
    const TemplateMeta* meta(std::string_view name) const;
    const FrameBuffer* get_image(std::string_view name);
    const FrameBuffer* arrow_image() const noexcept { return arrow_.empty() ? nullptr : &arrow_; }
    const FrameBuffer* arrow_image_for_width(int frame_width, int benchmark_width = 2560);

    MatchHit find_one(const ImageView& frame, std::string_view template_name, double threshold = 0.78,
                      bool use_default_roi = true, int roi_pad = 36);
    MatchHit find_in_roi(const ImageView& frame, std::string_view template_name, RectI custom_roi,
                         double threshold = 0.78);
    std::vector<MatchHit> find_all(const ImageView& frame, std::string_view template_name, RectI custom_roi = {},
                                   double threshold = 0.78, int max_hits = 12);

private:
    const PakArchive* pak_{nullptr};
    mutable std::mutex mutex_;
    std::unordered_map<std::string, TemplateMeta> metas_;
    std::unordered_map<std::string, FrameBuffer> decoded_;
    std::unordered_map<std::string, FrameBuffer> scaled_cache_;
    std::unordered_map<int, FrameBuffer> scaled_arrows_;
    FrameBuffer arrow_;
};

} // namespace okef
