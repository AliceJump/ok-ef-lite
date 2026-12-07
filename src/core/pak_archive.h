#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace okef {

inline constexpr std::uint16_t kPakFlagZlib = 0x0001u;
inline constexpr std::uint16_t kPakFlagLzma = 0x0002u;

#pragma pack(push, 1)
struct PakHeader {
    char magic[4];           // "OEFK"
    std::uint32_t version;   // 1
    std::uint32_t entry_count;
    std::uint64_t index_offset;
    std::uint64_t string_table_offset;
    std::uint32_t reserved;
};

struct PakIndexEntry {
    std::uint64_t path_hash;
    std::uint64_t data_offset;
    std::uint32_t stored_size;
    std::uint32_t raw_size;
    std::uint32_t crc32;
    std::uint32_t path_offset;
    std::uint16_t path_len;
    std::uint16_t flags;
};
#pragma pack(pop)

struct PakView {
    const std::uint8_t* data{nullptr};
    std::size_t size{0};
    std::uint32_t crc32{0};
    std::string_view path{};

    bool valid() const noexcept { return data != nullptr; }
    std::string_view as_string() const noexcept {
        return data ? std::string_view(reinterpret_cast<const char*>(data), size) : std::string_view{};
    }
    std::span<const std::uint8_t> as_span() const noexcept {
        return data ? std::span<const std::uint8_t>(data, size) : std::span<const std::uint8_t>{};
    }
};

std::uint64_t fnv1a64(std::string_view s) noexcept;
std::uint32_t compute_crc32(const void* data, std::size_t len) noexcept;
bool zlib_decompress(const std::uint8_t* src, std::size_t src_len, std::vector<std::uint8_t>& out, std::size_t expected_raw = 0);
bool lzma1_decompress(std::uint8_t prop0, const std::uint8_t* src, std::size_t src_len,
                      std::vector<std::uint8_t>& out, std::size_t out_len);

class PakArchive {
public:
    PakArchive() = default;
    ~PakArchive();

    PakArchive(const PakArchive&) = delete;
    PakArchive& operator=(const PakArchive&) = delete;

    bool open(const std::wstring& file_path, std::string* error_out = nullptr);
    void close() noexcept;

    bool is_open() const noexcept { return base_ != nullptr; }
    std::size_t file_size() const noexcept { return file_size_; }
    std::uint32_t entry_count() const noexcept { return entry_count_; }

    PakView find(std::string_view virtual_path) const noexcept;
    void evict_cached(std::string_view virtual_path) const noexcept;
    void evict_all_except(std::string_view keep_virtual_path = {}) const noexcept;

    bool verify_all(std::string* error_out = nullptr) const;
    std::vector<std::string_view> list_paths(std::string_view prefix = {}) const;

private:
    std::string_view entry_path(const PakIndexEntry& e) const noexcept;

    void* file_handle_{nullptr};
    void* map_handle_{nullptr};
    const std::uint8_t* base_{nullptr};
    std::size_t file_size_{0};
    std::uint32_t entry_count_{0};
    const PakIndexEntry* entries_{nullptr};
    const char* strings_{nullptr};
    std::size_t strings_limit_{0};
    mutable std::mutex inflate_mu_;
    mutable std::unordered_map<std::uint32_t, std::unique_ptr<std::vector<std::uint8_t>>> inflated_cache_;
};

} // namespace okef
