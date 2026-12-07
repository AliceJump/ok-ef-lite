#include "pak_archive.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <malloc.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace okef {

std::uint64_t fnv1a64(std::string_view s) noexcept {
    std::uint64_t h = 0xCBF29CE484222325ULL;
    for (unsigned char c : s) {
        h ^= static_cast<std::uint64_t>(c);
        h *= 0x100000001B3ULL;
    }
    return h;
}

std::uint32_t compute_crc32(const void* data, std::size_t len) noexcept {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < len; ++i)
        crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

namespace {

struct BitStream {
    const std::uint8_t* data{};
    std::size_t size{};
    std::size_t byte_pos{};
    std::uint32_t bit_buf{};
    int bit_cnt{};

    bool ensure(int n) noexcept {
        while (bit_cnt < n) {
            if (byte_pos >= size)
                return false;
            bit_buf |= static_cast<std::uint32_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8;
        }
        return true;
    }
    std::uint32_t peek(int n) const noexcept { return bit_buf & ((1u << n) - 1u); }
    void drop(int n) noexcept {
        bit_buf >>= n;
        bit_cnt -= n;
    }
    bool read_bits(int n, std::uint32_t& out) noexcept {
        if (n == 0) {
            out = 0;
            return true;
        }
        if (!ensure(n))
            return false;
        out = peek(n);
        drop(n);
        return true;
    }
    void align_byte() noexcept {
        int rem = bit_cnt & 7;
        if (rem)
            drop(rem);
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<int, kMaxBits + 1> count{};
    std::array<int, 320> symbols{};

    bool build(const std::uint8_t* lengths, int num_syms) noexcept {
        count.fill(0);
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] > kMaxBits)
                return false;
            count[lengths[i]]++;
        }
        if (count[0] == num_syms)
            return true;
        std::array<int, kMaxBits + 1> offs{};
        int sum = 0;
        for (int b = 1; b <= kMaxBits; ++b) {
            offs[b] = sum;
            sum += count[b];
        }
        for (int i = 0; i < num_syms; ++i) {
            int len = lengths[i];
            if (len != 0)
                symbols[offs[len]++] = i;
        }
        return true;
    }

    bool decode(BitStream& bs, int& sym_out) const noexcept {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            std::uint32_t bit = 0;
            if (!bs.read_bits(1, bit))
                return false;
            code |= static_cast<int>(bit);
            int c = count[len];
            if (code - c < first) {
                sym_out = symbols[index + (code - first)];
                return true;
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

bool inflate_raw(const std::uint8_t* src, std::size_t src_len, std::vector<std::uint8_t>& out) {
    static constexpr int kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr int kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr int kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr int kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr int kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    BitStream bs{src, src_len, 0, 0, 0};
    std::uint32_t bfinal = 0;
    do {
        std::uint32_t btype = 0;
        if (!bs.read_bits(1, bfinal) || !bs.read_bits(2, btype))
            return false;
        if (btype == 0) {
            bs.align_byte();
            std::uint32_t len = 0, nlen = 0;
            if (!bs.read_bits(16, len) || !bs.read_bits(16, nlen))
                return false;
            if ((len ^ 0xFFFFu) != nlen)
                return false;
            for (std::uint32_t i = 0; i < len; ++i) {
                std::uint32_t b = 0;
                if (!bs.read_bits(8, b))
                    return false;
                out.push_back(static_cast<std::uint8_t>(b));
            }
        } else if (btype == 1 || btype == 2) {
            HuffTable lit_tab, dist_tab;
            if (btype == 1) {
                std::array<std::uint8_t, 288> ll{};
                std::array<std::uint8_t, 32> dl{};
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                dl.fill(5);
                lit_tab.build(ll.data(), 288);
                dist_tab.build(dl.data(), 32);
            } else {
                std::uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!bs.read_bits(5, hlit) || !bs.read_bits(5, hdist) || !bs.read_bits(4, hclen))
                    return false;
                hlit += 257;
                hdist += 1;
                hclen += 4;
                std::array<std::uint8_t, 19> cl{};
                for (std::uint32_t i = 0; i < hclen; ++i) {
                    std::uint32_t v = 0;
                    if (!bs.read_bits(3, v))
                        return false;
                    cl[kOrder[i]] = static_cast<std::uint8_t>(v);
                }
                HuffTable code_tab;
                if (!code_tab.build(cl.data(), 19))
                    return false;
                std::array<std::uint8_t, 320> lens{};
                std::uint32_t idx = 0, total = hlit + hdist;
                while (idx < total) {
                    int sym = 0;
                    if (!code_tab.decode(bs, sym))
                        return false;
                    if (sym < 16) {
                        lens[idx++] = static_cast<std::uint8_t>(sym);
                    } else {
                        std::uint32_t rep = 0;
                        std::uint8_t val = 0;
                        if (sym == 16) {
                            if (idx == 0 || !bs.read_bits(2, rep))
                                return false;
                            val = lens[idx - 1];
                            rep += 3;
                        } else if (sym == 17) {
                            if (!bs.read_bits(3, rep))
                                return false;
                            rep += 3;
                        } else {
                            if (!bs.read_bits(7, rep))
                                return false;
                            rep += 11;
                        }
                        if (idx + rep > total)
                            return false;
                        for (std::uint32_t r = 0; r < rep; ++r)
                            lens[idx++] = val;
                    }
                }
                if (!lit_tab.build(lens.data(), static_cast<int>(hlit)) ||
                    !dist_tab.build(lens.data() + hlit, static_cast<int>(hdist)))
                    return false;
            }
            for (;;) {
                int sym = 0;
                if (!lit_tab.decode(bs, sym))
                    return false;
                if (sym < 256) {
                    out.push_back(static_cast<std::uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    sym -= 257;
                    if (sym >= 29)
                        return false;
                    std::uint32_t extra = 0;
                    if (!bs.read_bits(kLenExtra[sym], extra))
                        return false;
                    int length = kLenBase[sym] + static_cast<int>(extra);
                    int dsym = 0;
                    if (!dist_tab.decode(bs, dsym) || dsym >= 30)
                        return false;
                    std::uint32_t dextra = 0;
                    if (!bs.read_bits(kDistExtra[dsym], dextra))
                        return false;
                    std::size_t dist = static_cast<std::size_t>(kDistBase[dsym] + dextra);
                    if (dist == 0 || dist > out.size())
                        return false;
                    for (int k = 0; k < length; ++k)
                        out.push_back(out[out.size() - dist]);
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);
    return true;
}

} // namespace

bool zlib_decompress(const std::uint8_t* src, std::size_t src_len, std::vector<std::uint8_t>& out, std::size_t expected_raw) {
    out.clear();
    if (expected_raw > 0)
        out.reserve(expected_raw);
    if (!src || src_len < 2)
        return false;
    std::size_t offset = 0;
    if ((src[0] & 0x0Fu) == 8u && (((static_cast<unsigned>(src[0]) << 8) | src[1]) % 31u) == 0u) {
        offset = 2;
        if (src[1] & 0x20u)
            offset += 4;
        if (src_len < offset + 4)
            return false;
        return inflate_raw(src + offset, src_len - offset - 4, out);
    }
    return inflate_raw(src, src_len, out);
}

bool lzma1_decompress(std::uint8_t prop0, const std::uint8_t* src, std::size_t src_len,
                      std::vector<std::uint8_t>& out, std::size_t out_len) {
    out.clear();
    if (out_len == 0)
        return true;
    if (!src || src_len < 5)
        return false;
    unsigned d = prop0;
    if (d >= 9 * 5 * 5)
        return false;
    const unsigned lc = d % 9;
    d /= 9;
    const unsigned lp = d % 5;
    const unsigned pb = d / 5;

    constexpr std::uint32_t kTopValue = 1u << 24;
    constexpr int kBitModelTotal = 2048;
    constexpr int kNumMoveBits = 5;

    std::vector<std::uint16_t> is_match(12u << pb, 1024), is_rep(12, 1024), is_rep_g0(12, 1024),
        is_rep_g1(12, 1024), is_rep_g2(12, 1024), is_rep0_long(12u << pb, 1024),
        pos_slot(4 * 64, 1024), spec_pos(115, 1024), align_prob(16, 1024),
        lit_probs(static_cast<std::size_t>(0x300) << (lc + lp), 1024);

    struct LenDec {
        std::uint16_t choice{1024}, choice2{1024};
        std::vector<std::uint16_t> low, mid, high;
        explicit LenDec(unsigned p)
            : low(static_cast<std::size_t>(8) << p, 1024),
              mid(static_cast<std::size_t>(8) << p, 1024),
              high(256, 1024) {}
    } len_dec(pb), rep_len_dec(pb);

    std::size_t spos = 0;
    auto rd_byte = [&]() noexcept -> std::uint8_t { return spos < src_len ? src[spos++] : 0; };
    if (rd_byte() != 0)
        return false;
    std::uint32_t range = 0xFFFFFFFFu, code = 0;
    for (int i = 0; i < 4; ++i)
        code = (code << 8) | rd_byte();

    auto norm = [&]() noexcept {
        if (range < kTopValue) {
            range <<= 8;
            code = (code << 8) | rd_byte();
        }
    };
    auto dec_bit = [&](std::uint16_t& prob) noexcept -> unsigned {
        norm();
        const std::uint32_t bound = (range >> 11) * prob;
        if (code < bound) {
            range = bound;
            prob = static_cast<std::uint16_t>(prob + ((kBitModelTotal - prob) >> kNumMoveBits));
            return 0;
        }
        range -= bound;
        code -= bound;
        prob = static_cast<std::uint16_t>(prob - (prob >> kNumMoveBits));
        return 1;
    };
    auto tree_dec = [&](std::uint16_t* probs, int num_bits) noexcept -> unsigned {
        unsigned m = 1;
        for (int i = 0; i < num_bits; ++i)
            m = (m << 1) | dec_bit(probs[m]);
        return m - (1u << num_bits);
    };
    auto rev_tree_dec = [&](std::uint16_t* probs, int num_bits) noexcept -> unsigned {
        unsigned m = 1, sym = 0;
        for (int i = 0; i < num_bits; ++i) {
            const unsigned bit = dec_bit(probs[m]);
            m = (m << 1) | bit;
            sym |= (bit << i);
        }
        return sym;
    };
    auto dec_len = [&](LenDec& ld, unsigned pos_state) noexcept -> unsigned {
        if (dec_bit(ld.choice) == 0)
            return tree_dec(&ld.low[pos_state << 3], 3);
        if (dec_bit(ld.choice2) == 0)
            return 8 + tree_dec(&ld.mid[pos_state << 3], 3);
        return 16 + tree_dec(ld.high.data(), 8);
    };

    out.reserve(out_len);
    const unsigned pos_mask = (1u << pb) - 1u;
    const unsigned lp_mask = (1u << lp) - 1u;
    unsigned state = 0;
    std::size_t rep0 = 1, rep1 = 1, rep2 = 1, rep3 = 1;

    while (out.size() < out_len) {
        const unsigned pos_state = static_cast<unsigned>(out.size()) & pos_mask;
        if (dec_bit(is_match[(state << pb) + pos_state]) == 0) {
            const std::uint8_t prev_b = out.empty() ? 0 : out.back();
            const std::size_t lit_st = ((out.size() & lp_mask) << lc) + (prev_b >> (8 - lc));
            std::uint16_t* probs = &lit_probs[static_cast<std::size_t>(0x300) * lit_st];
            unsigned sym = 1;
            if (state >= 7) {
                unsigned match_b = (out.size() >= rep0) ? out[out.size() - rep0] : 0;
                do {
                    const unsigned match_bit = (match_b >> 7) & 1u;
                    match_b <<= 1;
                    const unsigned bit = dec_bit(probs[((1 + match_bit) << 8) + sym]);
                    sym = (sym << 1) | bit;
                    if (match_bit != bit)
                        break;
                } while (sym < 0x100);
            }
            while (sym < 0x100)
                sym = (sym << 1) | dec_bit(probs[sym]);
            out.push_back(static_cast<std::uint8_t>(sym & 0xFFu));
            state = (state < 4) ? 0 : (state < 10 ? state - 3 : state - 6);
        } else {
            unsigned len = 0;
            if (dec_bit(is_rep[state]) != 0) {
                if (dec_bit(is_rep_g0[state]) == 0) {
                    if (dec_bit(is_rep0_long[(state << pb) + pos_state]) == 0) {
                        if (out.size() < rep0)
                            return false;
                        state = state < 7 ? 9 : 11;
                        out.push_back(out[out.size() - rep0]);
                        continue;
                    }
                } else {
                    std::size_t dist = 0;
                    if (dec_bit(is_rep_g1[state]) == 0) {
                        dist = rep1;
                    } else {
                        if (dec_bit(is_rep_g2[state]) == 0) {
                            dist = rep2;
                        } else {
                            dist = rep3;
                            rep3 = rep2;
                        }
                        rep2 = rep1;
                    }
                    rep1 = rep0;
                    rep0 = dist;
                }
                len = dec_len(rep_len_dec, pos_state) + 2;
                state = state < 7 ? 8 : 11;
            } else {
                rep3 = rep2;
                rep2 = rep1;
                rep1 = rep0;
                len = dec_len(len_dec, pos_state) + 2;
                state = state < 7 ? 7 : 10;
                const unsigned pslot = tree_dec(&pos_slot[(len - 2 < 4 ? len - 2 : 3) * 64], 6);
                if (pslot < 4) {
                    rep0 = pslot + 1;
                } else {
                    const int direct_bits = static_cast<int>((pslot >> 1) - 1);
                    std::size_t dist = (2u | (pslot & 1u));
                    if (pslot < 14) {
                        dist <<= direct_bits;
                        dist += rev_tree_dec(&spec_pos[dist - pslot], direct_bits);
                    } else {
                        for (int i = 0; i < direct_bits - 4; ++i) {
                            norm();
                            range >>= 1;
                            code -= range;
                            const std::uint32_t t = 0u - (code >> 31);
                            code += range & t;
                            dist = (dist << 1) + (t + 1u);
                        }
                        dist <<= 4;
                        dist += rev_tree_dec(align_prob.data(), 4);
                    }
                    rep0 = dist + 1;
                }
            }
            if (rep0 == 0 || rep0 > out.size())
                return false;
            const std::size_t copy_n = len < (out_len - out.size()) ? len : (out_len - out.size());
            for (std::size_t i = 0; i < copy_n; ++i)
                out.push_back(out[out.size() - rep0]);
        }
    }
    return true;
}

PakArchive::~PakArchive() {
    close();
}

void PakArchive::close() noexcept {
    {
        std::lock_guard<std::mutex> lk(inflate_mu_);
        inflated_cache_.clear();
    }
    if (base_) {
        UnmapViewOfFile(base_);
        base_ = nullptr;
    }
    if (map_handle_) {
        CloseHandle(static_cast<HANDLE>(map_handle_));
        map_handle_ = nullptr;
    }
    if (file_handle_ && file_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(file_handle_));
    }
    file_handle_ = nullptr;
    file_size_ = 0;
    entry_count_ = 0;
    entries_ = nullptr;
    strings_ = nullptr;
    strings_limit_ = 0;
}

bool PakArchive::open(const std::wstring& file_path, std::string* error_out) {
    close();
    HANDLE hf = CreateFileW(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) {
        if (error_out)
            *error_out = "Cannot open okef.pak";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(hf, &sz) || sz.QuadPart < static_cast<LONGLONG>(sizeof(PakHeader))) {
        CloseHandle(hf);
        if (error_out)
            *error_out = "Invalid okef.pak size";
        return false;
    }
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hm) {
        CloseHandle(hf);
        if (error_out)
            *error_out = "CreateFileMappingW failed for okef.pak";
        return false;
    }
    const auto* mapped = static_cast<const std::uint8_t*>(MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0));
    if (!mapped) {
        CloseHandle(hm);
        CloseHandle(hf);
        if (error_out)
            *error_out = "MapViewOfFile failed for okef.pak";
        return false;
    }

    file_handle_ = hf;
    map_handle_ = hm;
    base_ = mapped;
    file_size_ = static_cast<std::size_t>(sz.QuadPart);

    PakHeader hdr{};
    std::memcpy(&hdr, base_, sizeof(hdr));
    if (std::memcmp(hdr.magic, "OEFK", 4) != 0 || hdr.version != 1) {
        close();
        if (error_out)
            *error_out = "Bad okef.pak magic or version";
        return false;
    }
    const std::size_t idx_bytes = static_cast<std::size_t>(hdr.entry_count) * sizeof(PakIndexEntry);
    if (hdr.index_offset > file_size_ || idx_bytes > file_size_ - hdr.index_offset ||
        hdr.string_table_offset > hdr.index_offset) {
        close();
        if (error_out)
            *error_out = "Corrupt okef.pak offsets";
        return false;
    }
    entry_count_ = hdr.entry_count;
    entries_ = reinterpret_cast<const PakIndexEntry*>(base_ + hdr.index_offset);
    strings_ = reinterpret_cast<const char*>(base_ + hdr.string_table_offset);
    strings_limit_ = static_cast<std::size_t>(hdr.index_offset - hdr.string_table_offset);
    return true;
}

std::string_view PakArchive::entry_path(const PakIndexEntry& e) const noexcept {
    if (!strings_ || static_cast<std::size_t>(e.path_offset) + e.path_len > strings_limit_)
        return {};
    return std::string_view(strings_ + e.path_offset, e.path_len);
}

PakView PakArchive::find(std::string_view virtual_path) const noexcept {
    if (!base_ || !entries_ || entry_count_ == 0)
        return {};
    const std::uint64_t target = fnv1a64(virtual_path);
    std::uint32_t lo = 0, hi = entry_count_;
    while (lo < hi) {
        const std::uint32_t mid = lo + (hi - lo) / 2;
        if (entries_[mid].path_hash < target)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (std::uint32_t i = lo; i < entry_count_ && entries_[i].path_hash == target; ++i) {
        const auto& e = entries_[i];
        const auto p = entry_path(e);
        if (p == virtual_path) {
            if (e.data_offset + e.stored_size > file_size_)
                return {};
            if ((e.flags & (kPakFlagZlib | kPakFlagLzma)) != 0) {
                try {
                    std::lock_guard<std::mutex> lk(inflate_mu_);
                    auto it = inflated_cache_.find(i);
                    if (it == inflated_cache_.end()) {
                        auto buf = std::make_unique<std::vector<std::uint8_t>>();
                        bool ok = false;
                        if ((e.flags & kPakFlagLzma) != 0) {
                            if (e.stored_size >= 6) {
                                ok = lzma1_decompress(*(base_ + e.data_offset), base_ + e.data_offset + 1,
                                                      e.stored_size - 1, *buf, e.raw_size);
                            }
                        } else {
                            ok = zlib_decompress(base_ + e.data_offset, e.stored_size, *buf, e.raw_size);
                        }
                        if (!ok || buf->size() != e.raw_size)
                            return {};
                        it = inflated_cache_.emplace(i, std::move(buf)).first;
                    }
                    return PakView{it->second->data(), it->second->size(), e.crc32, p};
                } catch (...) {
                    return {};
                }
            }
            return PakView{base_ + e.data_offset, e.stored_size, e.crc32, p};
        }
    }
    return {};
}

void PakArchive::evict_cached(std::string_view virtual_path) const noexcept {
    if (!base_ || !entries_ || entry_count_ == 0)
        return;
    const std::uint64_t target = fnv1a64(virtual_path);
    std::uint32_t lo = 0, hi = entry_count_;
    while (lo < hi) {
        const std::uint32_t mid = lo + (hi - lo) / 2;
        if (entries_[mid].path_hash < target)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (std::uint32_t i = lo; i < entry_count_ && entries_[i].path_hash == target; ++i) {
        if (entry_path(entries_[i]) == virtual_path) {
            std::lock_guard<std::mutex> lk(inflate_mu_);
            inflated_cache_.erase(i);
            return;
        }
    }
}

void PakArchive::evict_all_except(std::string_view keep_virtual_path) const noexcept {
    std::lock_guard<std::mutex> lk(inflate_mu_);
    for (auto it = inflated_cache_.begin(); it != inflated_cache_.end();) {
        if (!keep_virtual_path.empty() && it->first < entry_count_ &&
            entry_path(entries_[it->first]) == keep_virtual_path) {
            ++it;
        } else {
            it = inflated_cache_.erase(it);
        }
    }
    _heapmin();
}

bool PakArchive::verify_all(std::string* error_out) const {
    if (!base_ || !entries_) {
        if (error_out)
            *error_out = "PakArchive not open";
        return false;
    }
    for (std::uint32_t i = 0; i < entry_count_; ++i) {
        const auto& e = entries_[i];
        if (e.data_offset + e.stored_size > file_size_) {
            if (error_out)
                *error_out = "Entry out of bounds: " + std::string(entry_path(e));
            return false;
        }
        const std::uint32_t crc = compute_crc32(base_ + e.data_offset, e.stored_size);
        if (crc != e.crc32) {
            if (error_out)
                *error_out = "CRC mismatch on: " + std::string(entry_path(e));
            return false;
        }
    }
    return true;
}

std::vector<std::string_view> PakArchive::list_paths(std::string_view prefix) const {
    std::vector<std::string_view> out;
    if (!base_ || !entries_)
        return out;
    for (std::uint32_t i = 0; i < entry_count_; ++i) {
        auto p = entry_path(entries_[i]);
        if (prefix.empty() || p.starts_with(prefix))
            out.push_back(p);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace okef
