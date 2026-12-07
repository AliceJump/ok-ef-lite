#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace okef {

struct OknnOutput {
    std::vector<float> data;
    std::vector<std::int64_t> dims;
};

// Zero-DLL multi-threaded AVX2+FMA Q8/F32 neural network runtime (OKAPNN01 .oknn format, supports YOLOv8 & PP-OCR)
class OknnModel {
public:
    OknnModel();
    ~OknnModel();

    OknnModel(const OknnModel&) = delete;
    OknnModel& operator=(const OknnModel&) = delete;

    bool load_file(const std::filesystem::path& path, std::string* error_out = nullptr);
    bool load_memory(const std::uint8_t* bytes, std::size_t size, std::string* error_out = nullptr);
    void unload() noexcept;
    bool is_loaded() const noexcept;

    // Input layout: NCHW float32 [n, c, h, w]
    bool run(const float* input, int n, int c, int h, int w, OknnOutput& out,
             const std::atomic<bool>* cancel = nullptr, std::string* error_out = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace okef
