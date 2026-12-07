#pragma once

#include "../core/pak_archive.h"
#include "../vision/vision_avx2.h"
#include "oknn_engine.h"

#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace okef {

struct OcrBoxLine {
    std::string text;
    double confidence{0.0};
    RectI box;
};

struct YoloDetection {
    int class_id{0};
    std::string label{"battle_end"};
    float confidence{0.0f};
    RectI box;
};

class OcrEngine {
public:
    bool configure(const std::filesystem::path& models_dir, const PakArchive* pak = nullptr);
    bool ensure_loaded(std::string* error_out = nullptr);
    void unload() noexcept;
    void unload_if_idle(std::chrono::seconds max_idle = std::chrono::seconds(30)) noexcept;
    bool is_loaded() const noexcept;

    std::vector<OcrBoxLine> recognize(const ImageView& img, RectI roi = {}, double min_conf = 0.48,
                                      std::string* error_out = nullptr);
    OcrBoxLine recognize_single_line(const ImageView& line_crop, std::string* error_out = nullptr);
    std::string apply_text_fixes(std::string text) const;

private:
    mutable std::mutex mutex_;
    std::filesystem::path models_dir_;
    const PakArchive* pak_{nullptr};
    OknnModel det_;
    OknnModel rec_;
    std::vector<std::string> dict_; // index 0 = blank, 1..N = glyphs, last = " "
    std::vector<std::pair<std::string, std::string>> text_fixes_;
    std::chrono::steady_clock::time_point last_used_{};
};

class YoloDetector {
public:
    bool configure(const std::filesystem::path& models_dir);
    bool ensure_loaded(std::string* error_out = nullptr);
    void unload() noexcept;
    void unload_if_idle(std::chrono::seconds max_idle = std::chrono::seconds(30)) noexcept;
    bool is_loaded() const noexcept;

    std::vector<YoloDetection> detect(const ImageView& frame, float conf_thresh = 0.45f, float iou_thresh = 0.45f,
                                      std::string* error_out = nullptr);

private:
    mutable std::mutex mutex_;
    std::filesystem::path model_path_;
    OknnModel model_;
    std::chrono::steady_clock::time_point last_used_{};
};

} // namespace okef
