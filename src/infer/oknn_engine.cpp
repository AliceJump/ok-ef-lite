#include "oknn_engine.h"
#include "../core/pak_archive.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <immintrin.h>
#include <intrin.h>
#include <malloc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <type_traits>

namespace okef {

namespace {

constexpr char kMagic[8] = {'O', 'K', 'A', 'P', 'N', 'N', '0', '1'};
constexpr char kMagicZ[8] = {'O', 'K', 'A', 'P', 'N', 'Z', '0', '1'};
constexpr char kMagicL[8] = {'O', 'K', 'A', 'P', 'N', 'L', '0', '1'};

enum DType : std::uint8_t { kF32 = 0, kI64 = 1 };
enum Storage : std::uint8_t {
    kStoreF32 = 0,
    kStoreF16 = 1,
    kStoreQ8Row = 2,
    kStoreI64 = 3,
    kStoreQ4Group = 4,   // group size 32
    kStoreQ4Group64 = 5  // group size 64
};

enum Opcode : std::uint8_t {
    kOpConv = 1,
    kOpConvTranspose = 2,
    kOpMaxPool = 3,
    kOpAveragePool = 4,
    kOpGlobalAveragePool = 5,
    kOpResize = 6,
    kOpMatMul = 7,
    kOpMatMulTransB = 8,
    kOpAdd = 9,
    kOpSub = 10,
    kOpMul = 11,
    kOpDiv = 12,
    kOpPow = 13,
    kOpRelu = 14,
    kOpSigmoid = 15,
    kOpHardSigmoid = 16,
    kOpSqrt = 17,
    kOpErf = 18,
    kOpReduceMean = 19,
    kOpSoftmax = 20,
    kOpConcat = 21,
    kOpReshape = 22,
    kOpTranspose = 23,
    kOpSqueeze = 24,
    kOpUnsqueeze = 25,
    kOpSlice = 26,
    kOpShape = 27,
    kOpBatchNorm = 28,
    kOpSplit = 29,
};

struct InferTlsScratch {
    std::vector<float> b0, b1, b2, b3;
    std::vector<float> w0, w1;
    std::vector<float> col, out;

    void clear() noexcept {
        std::vector<float>().swap(b0);
        std::vector<float>().swap(b1);
        std::vector<float>().swap(b2);
        std::vector<float>().swap(b3);
        std::vector<float>().swap(w0);
        std::vector<float>().swap(w1);
        std::vector<float>().swap(col);
        std::vector<float>().swap(out);
    }
};

thread_local InferTlsScratch g_tls;

inline float hsum256(__m256 v) noexcept {
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 sum = _mm_add_ps(lo, hi);
    sum = _mm_add_ps(sum, _mm_movehl_ps(sum, sum));
    sum = _mm_add_ss(sum, _mm_shuffle_ps(sum, sum, 1));
    return _mm_cvtss_f32(sum);
}

bool has_avx2_fma() noexcept {
    static const bool supported = [] {
        int info[4]{};
        __cpuid(info, 0);
        if (info[0] < 7)
            return false;
        __cpuid(info, 1);
        const bool osxsave = (info[2] & (1 << 27)) != 0;
        const bool avx = (info[2] & (1 << 28)) != 0;
        const bool fma = (info[2] & (1 << 12)) != 0;
        if (!osxsave || !avx || !fma)
            return false;
        const std::uint64_t xcr0 = _xgetbv(0);
        if ((xcr0 & 6) != 6)
            return false;
        __cpuidex(info, 7, 0);
        return (info[1] & (1 << 5)) != 0;
    }();
    return supported;
}

float fp16_to_fp32(std::uint16_t h) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(h & 0x8000u) << 16;
    std::uint32_t exp = (h >> 10) & 0x1Fu;
    std::uint32_t mant = h & 0x03FFu;
    std::uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            while ((mant & 0x0400u) == 0) {
                mant <<= 1;
                --exp;
            }
            ++exp;
            mant &= ~0x0400u;
            bits = sign | ((exp + 112u) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out{};
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

inline void unpack_q4_32_avx2(const std::uint8_t* p16, __m256 sv, float* out) noexcept {
    const __m128i mask0F = _mm_set1_epi8(0x0F);
    const __m128i bias8 = _mm_set1_epi8(8);
    const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p16));
    const __m128i lo = _mm_sub_epi8(_mm_and_si128(bytes, mask0F), bias8);
    const __m128i hi = _mm_sub_epi8(_mm_and_si128(_mm_srli_epi16(bytes, 4), mask0F), bias8);
    const __m128i v0_15 = _mm_unpacklo_epi8(lo, hi);
    const __m128i v16_31 = _mm_unpackhi_epi8(lo, hi);
    _mm256_storeu_ps(out + 0, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(v0_15)), sv));
    _mm256_storeu_ps(out + 8, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(v0_15, 8))), sv));
    _mm256_storeu_ps(out + 16, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(v16_31)), sv));
    _mm256_storeu_ps(out + 24, _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(v16_31, 8))), sv));
}

inline void unpack_q4_row_f32(const std::uint8_t* packed, const std::uint16_t* scales, int cols, int groupSize,
                              float* dst, bool useAvx2) noexcept {
    if (groupSize == 64) {
        const int fullGroups = cols >> 6;
        if (useAvx2) {
            for (int g = 0; g < fullGroups; ++g) {
                const __m256 sv = _mm256_set1_ps(fp16_to_fp32(scales[g]));
                const std::uint8_t* p = packed + std::ptrdiff_t(g) * 32;
                float* out = dst + std::ptrdiff_t(g) * 64;
                unpack_q4_32_avx2(p, sv, out);
                unpack_q4_32_avx2(p + 16, sv, out + 32);
            }
        } else {
            for (int g = 0; g < fullGroups; ++g) {
                const float s = fp16_to_fp32(scales[g]);
                const std::uint8_t* p = packed + std::ptrdiff_t(g) * 32;
                float* out = dst + std::ptrdiff_t(g) * 64;
                for (int j = 0; j < 32; ++j) {
                    const std::uint8_t byte = p[j];
                    out[2 * j] = static_cast<float>(static_cast<int>(byte & 0x0Fu) - 8) * s;
                    out[2 * j + 1] = static_cast<float>(static_cast<int>((byte >> 4) & 0x0Fu) - 8) * s;
                }
            }
        }
        const int remStart = fullGroups << 6;
        if (remStart < cols) {
            const float s = fp16_to_fp32(scales[fullGroups]);
            const std::uint8_t* p = packed + std::ptrdiff_t(fullGroups) * 32;
            for (int j = remStart; j < cols; ++j) {
                const int idx = j - remStart;
                const std::uint8_t byte = p[idx >> 1];
                const int nib = (idx & 1) ? static_cast<int>((byte >> 4) & 0x0Fu) : static_cast<int>(byte & 0x0Fu);
                dst[j] = static_cast<float>(nib - 8) * s;
            }
        }
        return;
    }

    const int fullGroups = cols >> 5;
    if (useAvx2) {
        for (int g = 0; g < fullGroups; ++g) {
            const __m256 sv = _mm256_set1_ps(fp16_to_fp32(scales[g]));
            unpack_q4_32_avx2(packed + std::ptrdiff_t(g) * 16, sv, dst + std::ptrdiff_t(g) * 32);
        }
    } else {
        for (int g = 0; g < fullGroups; ++g) {
            const float s = fp16_to_fp32(scales[g]);
            const std::uint8_t* p = packed + std::ptrdiff_t(g) * 16;
            float* out = dst + std::ptrdiff_t(g) * 32;
            for (int j = 0; j < 16; ++j) {
                const std::uint8_t byte = p[j];
                out[2 * j] = static_cast<float>(static_cast<int>(byte & 0x0Fu) - 8) * s;
                out[2 * j + 1] = static_cast<float>(static_cast<int>((byte >> 4) & 0x0Fu) - 8) * s;
            }
        }
    }
    const int remStart = fullGroups << 5;
    if (remStart < cols) {
        const float s = fp16_to_fp32(scales[fullGroups]);
        const std::uint8_t* p = packed + std::ptrdiff_t(fullGroups) * 16;
        for (int j = remStart; j < cols; ++j) {
            const int idx = j - remStart;
            const std::uint8_t byte = p[idx >> 1];
            const int nib = (idx & 1) ? static_cast<int>((byte >> 4) & 0x0Fu) : static_cast<int>(byte & 0x0Fu);
            dst[j] = static_cast<float>(nib - 8) * s;
        }
    }
}

std::size_t element_count(const std::vector<std::int64_t>& dims) noexcept {
    std::size_t n = 1;
    for (const auto d : dims) {
        if (d < 0)
            return 0;
        n *= static_cast<std::size_t>(d);
    }
    return n;
}

inline float fast_exp(float x) noexcept {
    x = std::clamp(x, -87.3f, 88.3f);
    const float z = x * 1.4426950408889634f;
    const int ki = static_cast<int>(z >= 0.f ? z + 0.5f : z - 0.5f);
    const float r = x - static_cast<float>(ki) * 0.6931471805599453f;
    const float p = 1.f + r * (1.f + r * (0.5f + r * (0.16666667f + r * (0.041666668f + r * 0.0083333338f))));
    const std::uint32_t bits = static_cast<std::uint32_t>((ki + 127) << 23);
    float scale{};
    std::memcpy(&scale, &bits, sizeof(scale));
    return p * scale;
}

inline float fast_erf(float x) noexcept {
    const float ax = std::fabs(x);
    const float t = 1.f / (1.f + 0.3275911f * ax);
    const float p =
        (((((1.061405429f * t - 1.453152027f) * t + 1.421413741f) * t - 0.284496736f) * t + 0.254829592f) * t);
    const float y = 1.f - p * fast_exp(-ax * ax);
    return x < 0.f ? -y : y;
}

void gemmRowQ8Range_avx2(int rows, int cols, int k, const float* a, const std::int8_t* qB, const float* scalesB,
                         const float* bias, float* c, int colStart, int colEnd) {
    if (rows <= 0 || colStart >= colEnd)
        return;
    const int mTile = (std::ptrdiff_t(rows) * k <= 16384) ? rows : 32;
    for (int m0 = 0; m0 < rows; m0 += mTile) {
        const int m1 = std::min(rows, m0 + mTile);
        int n = colStart;
        for (; n + 3 < colEnd; n += 4) {
            const float s0 = scalesB[n], s1 = scalesB[n + 1], s2 = scalesB[n + 2], s3 = scalesB[n + 3];
            const float bias0 = bias ? bias[n] : 0.f;
            const float bias1 = bias ? bias[n + 1] : 0.f;
            const float bias2 = bias ? bias[n + 2] : 0.f;
            const float bias3 = bias ? bias[n + 3] : 0.f;
            const std::int8_t* b0 = qB + std::ptrdiff_t(n) * k;
            const std::int8_t* b1 = qB + std::ptrdiff_t(n + 1) * k;
            const std::int8_t* b2 = qB + std::ptrdiff_t(n + 2) * k;
            const std::int8_t* b3 = qB + std::ptrdiff_t(n + 3) * k;
            for (int m = m0; m < m1; ++m) {
                const float* aRow = a + std::ptrdiff_t(m) * k;
                float* cRow = c + std::ptrdiff_t(m) * cols;
                __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
                __m256 acc2 = _mm256_setzero_ps(), acc3 = _mm256_setzero_ps();
                int i = 0;
                for (; i + 7 < k; i += 8) {
                    __m256 va = _mm256_loadu_ps(aRow + i);
                    __m256i q0 = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b0 + i)));
                    __m256i q1 = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b1 + i)));
                    __m256i q2 = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b2 + i)));
                    __m256i q3 = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b3 + i)));
                    acc0 = _mm256_fmadd_ps(va, _mm256_cvtepi32_ps(q0), acc0);
                    acc1 = _mm256_fmadd_ps(va, _mm256_cvtepi32_ps(q1), acc1);
                    acc2 = _mm256_fmadd_ps(va, _mm256_cvtepi32_ps(q2), acc2);
                    acc3 = _mm256_fmadd_ps(va, _mm256_cvtepi32_ps(q3), acc3);
                }
                float d0 = hsum256(acc0), d1 = hsum256(acc1), d2 = hsum256(acc2), d3 = hsum256(acc3);
                for (; i < k; ++i) {
                    const float av = aRow[i];
                    d0 += av * b0[i];
                    d1 += av * b1[i];
                    d2 += av * b2[i];
                    d3 += av * b3[i];
                }
                cRow[n] = d0 * s0 + bias0;
                cRow[n + 1] = d1 * s1 + bias1;
                cRow[n + 2] = d2 * s2 + bias2;
                cRow[n + 3] = d3 * s3 + bias3;
            }
        }
        for (; n < colEnd; ++n) {
            const float s = scalesB[n];
            const float bn = bias ? bias[n] : 0.f;
            const std::int8_t* bRow = qB + std::ptrdiff_t(n) * k;
            for (int m = m0; m < m1; ++m) {
                const float* aRow = a + std::ptrdiff_t(m) * k;
                float* cRow = c + std::ptrdiff_t(m) * cols;
                __m256 acc = _mm256_setzero_ps();
                int i = 0;
                for (; i + 7 < k; i += 8) {
                    __m256 va = _mm256_loadu_ps(aRow + i);
                    __m256i qi = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(bRow + i)));
                    acc = _mm256_fmadd_ps(va, _mm256_cvtepi32_ps(qi), acc);
                }
                float sum = hsum256(acc);
                for (; i < k; ++i)
                    sum += aRow[i] * bRow[i];
                cRow[n] = sum * s + bn;
            }
        }
    }
}

void gemmRowQ4Range_avx2(int rows, int cols, int k, int groupsPerRow, int groupSize, const float* a,
                         const std::uint8_t* q4B, const std::uint16_t* scalesF16, const float* bias, float* c,
                         int colStart, int colEnd, bool useAvx2) {
    if (rows <= 0 || colStart >= colEnd)
        return;
    const std::size_t kSz = static_cast<std::size_t>(k);
    const std::ptrdiff_t rowPackedBytes = std::ptrdiff_t(groupsPerRow) * (groupSize >> 1);
    g_tls.b0.resize(kSz);
    int n = colStart;
    if (useAvx2) {
        g_tls.b1.resize(kSz);
        g_tls.b2.resize(kSz);
        g_tls.b3.resize(kSz);
        for (; n + 3 < colEnd; n += 4) {
            unpack_q4_row_f32(q4B + std::ptrdiff_t(n) * rowPackedBytes, scalesF16 + std::ptrdiff_t(n) * groupsPerRow,
                              k, groupSize, g_tls.b0.data(), true);
            unpack_q4_row_f32(q4B + std::ptrdiff_t(n + 1) * rowPackedBytes,
                              scalesF16 + std::ptrdiff_t(n + 1) * groupsPerRow, k, groupSize, g_tls.b1.data(), true);
            unpack_q4_row_f32(q4B + std::ptrdiff_t(n + 2) * rowPackedBytes,
                              scalesF16 + std::ptrdiff_t(n + 2) * groupsPerRow, k, groupSize, g_tls.b2.data(), true);
            unpack_q4_row_f32(q4B + std::ptrdiff_t(n + 3) * rowPackedBytes,
                              scalesF16 + std::ptrdiff_t(n + 3) * groupsPerRow, k, groupSize, g_tls.b3.data(), true);
            const float bias0 = bias ? bias[n] : 0.f;
            const float bias1 = bias ? bias[n + 1] : 0.f;
            const float bias2 = bias ? bias[n + 2] : 0.f;
            const float bias3 = bias ? bias[n + 3] : 0.f;
            const float* b0 = g_tls.b0.data();
            const float* b1 = g_tls.b1.data();
            const float* b2 = g_tls.b2.data();
            const float* b3 = g_tls.b3.data();
            for (int m = 0; m < rows; ++m) {
                const float* aRow = a + std::ptrdiff_t(m) * k;
                float* cRow = c + std::ptrdiff_t(m) * cols;
                __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
                __m256 acc2 = _mm256_setzero_ps(), acc3 = _mm256_setzero_ps();
                int i = 0;
                for (; i + 7 < k; i += 8) {
                    const __m256 va = _mm256_loadu_ps(aRow + i);
                    acc0 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b0 + i), acc0);
                    acc1 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b1 + i), acc1);
                    acc2 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b2 + i), acc2);
                    acc3 = _mm256_fmadd_ps(va, _mm256_loadu_ps(b3 + i), acc3);
                }
                float d0 = hsum256(acc0), d1 = hsum256(acc1), d2 = hsum256(acc2), d3 = hsum256(acc3);
                for (; i < k; ++i) {
                    const float av = aRow[i];
                    d0 += av * b0[i];
                    d1 += av * b1[i];
                    d2 += av * b2[i];
                    d3 += av * b3[i];
                }
                cRow[n] = d0 + bias0;
                cRow[n + 1] = d1 + bias1;
                cRow[n + 2] = d2 + bias2;
                cRow[n + 3] = d3 + bias3;
            }
        }
    }
    for (; n < colEnd; ++n) {
        unpack_q4_row_f32(q4B + std::ptrdiff_t(n) * rowPackedBytes, scalesF16 + std::ptrdiff_t(n) * groupsPerRow, k,
                          groupSize, g_tls.b0.data(), useAvx2);
        const float bn = bias ? bias[n] : 0.f;
        const float* bRow = g_tls.b0.data();
        for (int m = 0; m < rows; ++m) {
            const float* aRow = a + std::ptrdiff_t(m) * k;
            float sum = 0.f;
            int i = 0;
            if (useAvx2) {
                __m256 acc = _mm256_setzero_ps();
                for (; i + 7 < k; i += 8)
                    acc = _mm256_fmadd_ps(_mm256_loadu_ps(aRow + i), _mm256_loadu_ps(bRow + i), acc);
                sum = hsum256(acc);
            }
            for (; i < k; ++i)
                sum += aRow[i] * bRow[i];
            c[std::ptrdiff_t(m) * cols + n] = sum + bn;
        }
    }
}

void gemmRowF32Range(int rows, int cols, int k, const float* a, const float* bT, const float* bias, float* c,
                     int colStart, int colEnd) {
    if (rows <= 0 || colStart >= colEnd)
        return;
    for (int n = colStart; n < colEnd; ++n) {
        const float bn = bias ? bias[n] : 0.f;
        const float* bRow = bT + std::ptrdiff_t(n) * k;
        for (int m = 0; m < rows; ++m) {
            const float* aRow = a + std::ptrdiff_t(m) * k;
            float sum = 0.f;
            for (int i = 0; i < k; ++i)
                sum += aRow[i] * bRow[i];
            c[std::ptrdiff_t(m) * cols + n] = sum + bn;
        }
    }
}

void gemm1x1Q8Range_avx2(int /*oc*/, int hw, int ic, const std::int8_t* qW, const float* scalesW, const float* x,
                         const float* bias, float* y, int ocStart, int ocEnd) {
    for (int p0 = 0; p0 < hw; p0 += 32) {
        if (p0 + 31 < hw) {
            int o = ocStart;
            for (; o + 1 < ocEnd; o += 2) {
                const std::int8_t* w0 = qW + std::ptrdiff_t(o) * ic;
                const std::int8_t* w1 = qW + std::ptrdiff_t(o + 1) * ic;
                __m256 a00 = _mm256_setzero_ps(), a01 = _mm256_setzero_ps();
                __m256 a02 = _mm256_setzero_ps(), a03 = _mm256_setzero_ps();
                __m256 a10 = _mm256_setzero_ps(), a11 = _mm256_setzero_ps();
                __m256 a12 = _mm256_setzero_ps(), a13 = _mm256_setzero_ps();
                for (int c = 0; c < ic; ++c) {
                    const float* xp = x + std::ptrdiff_t(c) * hw + p0;
                    const __m256 xv0 = _mm256_loadu_ps(xp);
                    const __m256 xv1 = _mm256_loadu_ps(xp + 8);
                    const __m256 xv2 = _mm256_loadu_ps(xp + 16);
                    const __m256 xv3 = _mm256_loadu_ps(xp + 24);
                    const __m256 wc0 = _mm256_set1_ps(static_cast<float>(w0[c]));
                    const __m256 wc1 = _mm256_set1_ps(static_cast<float>(w1[c]));
                    a00 = _mm256_fmadd_ps(wc0, xv0, a00);
                    a01 = _mm256_fmadd_ps(wc0, xv1, a01);
                    a02 = _mm256_fmadd_ps(wc0, xv2, a02);
                    a03 = _mm256_fmadd_ps(wc0, xv3, a03);
                    a10 = _mm256_fmadd_ps(wc1, xv0, a10);
                    a11 = _mm256_fmadd_ps(wc1, xv1, a11);
                    a12 = _mm256_fmadd_ps(wc1, xv2, a12);
                    a13 = _mm256_fmadd_ps(wc1, xv3, a13);
                }
                const __m256 sv0 = _mm256_set1_ps(scalesW[o]);
                const __m256 bv0 = _mm256_set1_ps(bias ? bias[o] : 0.f);
                const __m256 sv1 = _mm256_set1_ps(scalesW[o + 1]);
                const __m256 bv1 = _mm256_set1_ps(bias ? bias[o + 1] : 0.f);
                float* y0 = y + std::ptrdiff_t(o) * hw + p0;
                float* y1 = y + std::ptrdiff_t(o + 1) * hw + p0;
                _mm256_storeu_ps(y0, _mm256_fmadd_ps(a00, sv0, bv0));
                _mm256_storeu_ps(y0 + 8, _mm256_fmadd_ps(a01, sv0, bv0));
                _mm256_storeu_ps(y0 + 16, _mm256_fmadd_ps(a02, sv0, bv0));
                _mm256_storeu_ps(y0 + 24, _mm256_fmadd_ps(a03, sv0, bv0));
                _mm256_storeu_ps(y1, _mm256_fmadd_ps(a10, sv1, bv1));
                _mm256_storeu_ps(y1 + 8, _mm256_fmadd_ps(a11, sv1, bv1));
                _mm256_storeu_ps(y1 + 16, _mm256_fmadd_ps(a12, sv1, bv1));
                _mm256_storeu_ps(y1 + 24, _mm256_fmadd_ps(a13, sv1, bv1));
            }
            if (o < ocEnd) {
                const std::int8_t* w = qW + std::ptrdiff_t(o) * ic;
                __m256 a0 = _mm256_setzero_ps(), a1 = _mm256_setzero_ps();
                __m256 a2 = _mm256_setzero_ps(), a3 = _mm256_setzero_ps();
                for (int c = 0; c < ic; ++c) {
                    const float* xp = x + std::ptrdiff_t(c) * hw + p0;
                    const __m256 wc = _mm256_set1_ps(static_cast<float>(w[c]));
                    a0 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp), a0);
                    a1 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 8), a1);
                    a2 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 16), a2);
                    a3 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 24), a3);
                }
                const __m256 sv = _mm256_set1_ps(scalesW[o]);
                const __m256 bv = _mm256_set1_ps(bias ? bias[o] : 0.f);
                float* yo = y + std::ptrdiff_t(o) * hw + p0;
                _mm256_storeu_ps(yo, _mm256_fmadd_ps(a0, sv, bv));
                _mm256_storeu_ps(yo + 8, _mm256_fmadd_ps(a1, sv, bv));
                _mm256_storeu_ps(yo + 16, _mm256_fmadd_ps(a2, sv, bv));
                _mm256_storeu_ps(yo + 24, _mm256_fmadd_ps(a3, sv, bv));
            }
        } else {
            for (int o = ocStart; o < ocEnd; ++o) {
                const float b = bias ? bias[o] : 0.f;
                const float s = scalesW[o];
                const __m256 sv = _mm256_set1_ps(s);
                const __m256 bv = _mm256_set1_ps(b);
                const std::int8_t* w = qW + std::ptrdiff_t(o) * ic;
                float* yo = y + std::ptrdiff_t(o) * hw;
                int p = p0;
                for (; p + 7 < hw; p += 8) {
                    __m256 a = _mm256_setzero_ps();
                    for (int c = 0; c < ic; ++c)
                        a = _mm256_fmadd_ps(_mm256_set1_ps(static_cast<float>(w[c])),
                                            _mm256_loadu_ps(x + std::ptrdiff_t(c) * hw + p), a);
                    _mm256_storeu_ps(yo + p, _mm256_fmadd_ps(a, sv, bv));
                }
                for (; p < hw; ++p) {
                    float r = 0.f;
                    for (int c = 0; c < ic; ++c)
                        r += static_cast<float>(w[c]) * x[std::ptrdiff_t(c) * hw + p];
                    yo[p] = r * s + b;
                }
            }
        }
    }
}

void gemm1x1F32Range(int /*oc*/, int hw, int ic, const float* w, const float* x, const float* bias, float* y,
                     int yStride, int ocStart, int ocEnd) {
    for (int o = ocStart; o < ocEnd; ++o) {
        const float b = bias ? bias[o] : 0.f;
        const float* wo = w + std::ptrdiff_t(o) * ic;
        float* yo = y + std::ptrdiff_t(o) * yStride;
        for (int p = 0; p < hw; ++p)
            yo[p] = b;
        for (int c = 0; c < ic; ++c) {
            const float wc = wo[c];
            const float* xc = x + std::ptrdiff_t(c) * hw;
            for (int p = 0; p < hw; ++p)
                yo[p] += wc * xc[p];
        }
    }
}

void gemm1x1Q4Range_avx2(int /*oc*/, int hw, int ic, int groupsPerRow, int groupSize, const std::uint8_t* q4W,
                         const std::uint16_t* scalesF16, const float* x, const float* bias, float* y, int ocStart,
                         int ocEnd, bool useAvx2) {
    if (hw <= 0 || ocStart >= ocEnd)
        return;
    const std::ptrdiff_t rowPackedBytes = std::ptrdiff_t(groupsPerRow) * (groupSize >> 1);
    g_tls.w0.resize(static_cast<std::size_t>(ic));
    if (!useAvx2) {
        for (int o = ocStart; o < ocEnd; ++o) {
            unpack_q4_row_f32(q4W + std::ptrdiff_t(o) * rowPackedBytes, scalesF16 + std::ptrdiff_t(o) * groupsPerRow,
                              ic, groupSize, g_tls.w0.data(), false);
            gemm1x1F32Range(1, hw, ic, g_tls.w0.data(), x, bias ? (bias + o) : nullptr, y + std::ptrdiff_t(o) * hw, hw,
                            0, 1);
        }
        return;
    }
    g_tls.w1.resize(static_cast<std::size_t>(ic));
    int o = ocStart;
    for (; o + 1 < ocEnd; o += 2) {
        unpack_q4_row_f32(q4W + std::ptrdiff_t(o) * rowPackedBytes, scalesF16 + std::ptrdiff_t(o) * groupsPerRow, ic,
                          groupSize, g_tls.w0.data(), true);
        unpack_q4_row_f32(q4W + std::ptrdiff_t(o + 1) * rowPackedBytes,
                          scalesF16 + std::ptrdiff_t(o + 1) * groupsPerRow, ic, groupSize, g_tls.w1.data(), true);
        const float* w0 = g_tls.w0.data();
        const float* w1 = g_tls.w1.data();
        const float b0 = bias ? bias[o] : 0.f;
        const float b1 = bias ? bias[o + 1] : 0.f;
        const __m256 bv0 = _mm256_set1_ps(b0);
        const __m256 bv1 = _mm256_set1_ps(b1);
        float* yo0 = y + std::ptrdiff_t(o) * hw;
        float* yo1 = y + std::ptrdiff_t(o + 1) * hw;
        int p = 0;
        for (; p + 31 < hw; p += 32) {
            __m256 a00 = bv0, a01 = bv0, a02 = bv0, a03 = bv0;
            __m256 a10 = bv1, a11 = bv1, a12 = bv1, a13 = bv1;
            for (int c = 0; c < ic; ++c) {
                const float* xp = x + std::ptrdiff_t(c) * hw + p;
                const __m256 xv0 = _mm256_loadu_ps(xp);
                const __m256 xv1 = _mm256_loadu_ps(xp + 8);
                const __m256 xv2 = _mm256_loadu_ps(xp + 16);
                const __m256 xv3 = _mm256_loadu_ps(xp + 24);
                const __m256 wc0 = _mm256_set1_ps(w0[c]);
                const __m256 wc1 = _mm256_set1_ps(w1[c]);
                a00 = _mm256_fmadd_ps(wc0, xv0, a00);
                a01 = _mm256_fmadd_ps(wc0, xv1, a01);
                a02 = _mm256_fmadd_ps(wc0, xv2, a02);
                a03 = _mm256_fmadd_ps(wc0, xv3, a03);
                a10 = _mm256_fmadd_ps(wc1, xv0, a10);
                a11 = _mm256_fmadd_ps(wc1, xv1, a11);
                a12 = _mm256_fmadd_ps(wc1, xv2, a12);
                a13 = _mm256_fmadd_ps(wc1, xv3, a13);
            }
            _mm256_storeu_ps(yo0 + p, a00);
            _mm256_storeu_ps(yo0 + p + 8, a01);
            _mm256_storeu_ps(yo0 + p + 16, a02);
            _mm256_storeu_ps(yo0 + p + 24, a03);
            _mm256_storeu_ps(yo1 + p, a10);
            _mm256_storeu_ps(yo1 + p + 8, a11);
            _mm256_storeu_ps(yo1 + p + 16, a12);
            _mm256_storeu_ps(yo1 + p + 24, a13);
        }
        for (; p + 7 < hw; p += 8) {
            __m256 a0 = bv0, a1 = bv1;
            for (int c = 0; c < ic; ++c) {
                const __m256 xv = _mm256_loadu_ps(x + std::ptrdiff_t(c) * hw + p);
                a0 = _mm256_fmadd_ps(_mm256_set1_ps(w0[c]), xv, a0);
                a1 = _mm256_fmadd_ps(_mm256_set1_ps(w1[c]), xv, a1);
            }
            _mm256_storeu_ps(yo0 + p, a0);
            _mm256_storeu_ps(yo1 + p, a1);
        }
        for (; p < hw; ++p) {
            float r0 = b0, r1 = b1;
            for (int c = 0; c < ic; ++c) {
                const float xv = x[std::ptrdiff_t(c) * hw + p];
                r0 += w0[c] * xv;
                r1 += w1[c] * xv;
            }
            yo0[p] = r0;
            yo1[p] = r1;
        }
    }
    if (o < ocEnd) {
        unpack_q4_row_f32(q4W + std::ptrdiff_t(o) * rowPackedBytes, scalesF16 + std::ptrdiff_t(o) * groupsPerRow, ic,
                          groupSize, g_tls.w0.data(), true);
        const float* w = g_tls.w0.data();
        const float b = bias ? bias[o] : 0.f;
        const __m256 bv = _mm256_set1_ps(b);
        float* yo = y + std::ptrdiff_t(o) * hw;
        int p = 0;
        for (; p + 31 < hw; p += 32) {
            __m256 a0 = bv, a1 = bv, a2 = bv, a3 = bv;
            for (int c = 0; c < ic; ++c) {
                const float* xp = x + std::ptrdiff_t(c) * hw + p;
                const __m256 wc = _mm256_set1_ps(w[c]);
                a0 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp), a0);
                a1 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 8), a1);
                a2 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 16), a2);
                a3 = _mm256_fmadd_ps(wc, _mm256_loadu_ps(xp + 24), a3);
            }
            _mm256_storeu_ps(yo + p, a0);
            _mm256_storeu_ps(yo + p + 8, a1);
            _mm256_storeu_ps(yo + p + 16, a2);
            _mm256_storeu_ps(yo + p + 24, a3);
        }
        for (; p + 7 < hw; p += 8) {
            __m256 a = bv;
            for (int c = 0; c < ic; ++c)
                a = _mm256_fmadd_ps(_mm256_set1_ps(w[c]), _mm256_loadu_ps(x + std::ptrdiff_t(c) * hw + p), a);
            _mm256_storeu_ps(yo + p, a);
        }
        for (; p < hw; ++p) {
            float r = b;
            for (int c = 0; c < ic; ++c)
                r += w[c] * x[std::ptrdiff_t(c) * hw + p];
            yo[p] = r;
        }
    }
}

void depthwiseConvS1Range_avx2(int /*ic*/, int ih, int iw, int oh, int ow, int kh, int kw, int pt, int pl,
                               const float* x, const float* w, const float* bias, float* y, int cStart, int cEnd) {
    for (int c = cStart; c < cEnd; ++c) {
        const float bv = bias ? bias[c] : 0.f;
        const __m256 bvec = _mm256_set1_ps(bv);
        const float* wcPtr = w + std::ptrdiff_t(c) * kh * kw;
        const float* xcPtr = x + std::ptrdiff_t(c) * ih * iw;
        float* ycPtr = y + std::ptrdiff_t(c) * oh * ow;
        for (int oy = 0; oy < oh; ++oy) {
            float* yRow = ycPtr + std::ptrdiff_t(oy) * ow;
            int oz = 0;
            for (; oz + 7 < ow; oz += 8)
                _mm256_storeu_ps(yRow + oz, bvec);
            for (; oz < ow; ++oz)
                yRow[oz] = bv;
            for (int ky = 0; ky < kh; ++ky) {
                const int iy = oy - pt + ky;
                if (iy < 0 || iy >= ih)
                    continue;
                const float* xRow = xcPtr + std::ptrdiff_t(iy) * iw;
                const float* wRow = wcPtr + std::ptrdiff_t(ky) * kw;
                for (int kx = 0; kx < kw; ++kx) {
                    const int ox0 = std::max(0, pl - kx);
                    const int ox1 = std::min(ow, iw + pl - kx);
                    if (ox0 >= ox1)
                        continue;
                    const float wc = wRow[kx];
                    const __m256 wv = _mm256_set1_ps(wc);
                    const float* xp = xRow + (ox0 - pl + kx);
                    int ox = ox0;
                    for (; ox + 7 < ox1; ox += 8) {
                        const __m256 xv = _mm256_loadu_ps(xp + (ox - ox0));
                        const __m256 yv = _mm256_loadu_ps(yRow + ox);
                        _mm256_storeu_ps(yRow + ox, _mm256_fmadd_ps(wv, xv, yv));
                    }
                    for (; ox < ox1; ++ox)
                        yRow[ox] += wc * xp[ox - ox0];
                }
            }
        }
    }
}

void matmulNNRange_avx2(int /*m*/, int n, int k, const float* a, const float* b, float* c, int rowStart, int rowEnd) {
    for (int i = rowStart; i < rowEnd; ++i) {
        const float* aRow = a + std::ptrdiff_t(i) * k;
        float* cRow = c + std::ptrdiff_t(i) * n;
        for (int j = 0; j < n; ++j)
            cRow[j] = 0.f;
        for (int p = 0; p < k; ++p) {
            const __m256 av = _mm256_set1_ps(aRow[p]);
            const float* bRow = b + std::ptrdiff_t(p) * n;
            int j = 0;
            for (; j + 7 < n; j += 8) {
                __m256 cv = _mm256_loadu_ps(cRow + j);
                cv = _mm256_fmadd_ps(av, _mm256_loadu_ps(bRow + j), cv);
                _mm256_storeu_ps(cRow + j, cv);
            }
            const float as = aRow[p];
            for (; j < n; ++j)
                cRow[j] += as * bRow[j];
        }
    }
}

struct Tensor {
    DType dtype{kF32};
    Storage storage{kStoreF32};
    std::vector<std::int64_t> dims;
    std::vector<float> f32;
    std::vector<std::int64_t> i64;
    std::uint32_t qRows{}, qCols{}, qGroupsPerRow{}, qGroupSize{32};
    std::vector<float> qScales;
    std::vector<std::int8_t> qData;
    std::vector<std::uint16_t> q4Scales;
    std::vector<std::uint8_t> q4Packed;

    std::size_t numel() const noexcept { return element_count(dims); }
    bool is_q4() const noexcept { return storage == kStoreQ4Group || storage == kStoreQ4Group64; }

    void reset() {
        dims.clear();
        std::vector<float>().swap(f32);
        std::vector<std::int64_t>().swap(i64);
        std::vector<float>().swap(qScales);
        std::vector<std::int8_t>().swap(qData);
        std::vector<std::uint16_t>().swap(q4Scales);
        std::vector<std::uint8_t>().swap(q4Packed);
        qRows = qCols = qGroupsPerRow = 0;
        qGroupSize = 32;
    }
};

struct Node {
    Opcode opcode{};
    std::vector<std::int32_t> inputs;
    std::vector<std::uint32_t> outputs;
    std::vector<std::int64_t> ints;
    std::vector<float> floats;
};

class WorkerPool {
public:
    WorkerPool() {
        const unsigned hw = std::thread::hardware_concurrency();
        numWorkers_ = static_cast<int>(std::clamp(hw ? hw : 2u, 2u, 4u)) - 1;
        workers_.reserve(static_cast<std::size_t>(numWorkers_));
        for (int idx = 0; idx < numWorkers_; ++idx)
            workers_.emplace_back(&WorkerPool::loop, this, idx);
    }
    ~WorkerPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
            ++epoch_;
        }
        cv_.notify_all();
        for (auto& w : workers_) {
            if (w.joinable())
                w.join();
        }
    }

    std::mutex& exec_mutex() noexcept { return execMutex_; }

    template <class Fn> void run(int total, int minPerTask, Fn&& fn) {
        const int threads = numWorkers_ + 1;
        const int parts = minPerTask > 0 ? std::min(threads, total / minPerTask) : threads;
        if (total <= 1 || parts <= 1) {
            fn(0, total);
            return;
        }
        using FnT = std::remove_reference_t<Fn>;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            invoke_ = [](void* p, int s, int e) { (*static_cast<FnT*>(p))(s, e); };
            ctx_ = &fn;
            total_ = total;
            parts_ = parts;
            remaining_ = parts - 1;
            ++epoch_;
        }
        cv_.notify_all();
        const int firstEnd = static_cast<int>(std::int64_t(total) / parts);
        fn(0, firstEnd);
        std::unique_lock<std::mutex> lock(mutex_);
        cvDone_.wait(lock, [&] { return remaining_ == 0; });
    }

    void trim_all_tls() {
        const int threads = numWorkers_ + 1;
        run(threads, 1, [](int, int) { g_tls.clear(); });
    }

private:
    void loop(int workerIdx) {
        std::unique_lock<std::mutex> lock(mutex_);
        std::uint64_t seen = 0;
        for (;;) {
            cv_.wait(lock, [&] { return quit_ || epoch_ != seen; });
            if (quit_)
                return;
            seen = epoch_;
            const int partIdx = workerIdx + 1;
            if (partIdx >= parts_)
                continue;
            auto inv = invoke_;
            void* ctx = ctx_;
            const int s = static_cast<int>((std::int64_t(partIdx) * total_) / parts_);
            const int e = static_cast<int>((std::int64_t(partIdx + 1) * total_) / parts_);
            lock.unlock();
            inv(ctx, s, e);
            lock.lock();
            if (--remaining_ == 0)
                cvDone_.notify_one();
        }
    }

    std::mutex execMutex_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable cvDone_;
    int numWorkers_{};
    std::vector<std::thread> workers_;
    void (*invoke_)(void*, int, int){};
    void* ctx_{};
    int total_{};
    int parts_{};
    int remaining_{};
    std::uint64_t epoch_{};
    bool quit_{};
};

WorkerPool& shared_worker_pool() {
    static WorkerPool instance;
    return instance;
}

struct ByteReader {
    const std::uint8_t* ptr{};
    std::size_t rem{};
    bool readRaw(void* dst, std::size_t n) noexcept {
        if (n > rem)
            return false;
        if (n)
            std::memcpy(dst, ptr, n);
        ptr += n;
        rem -= n;
        return true;
    }
    template <class T> bool read(T& out) noexcept { return readRaw(&out, sizeof(T)); }
    template <class T> bool readVec(std::vector<T>& out, std::size_t count) {
        out.resize(count);
        return readRaw(out.data(), count * sizeof(T));
    }
    template <class T> bool readVecShuffled(std::vector<T>& out, std::size_t count, bool shuffled) {
        const std::size_t totalBytes = count * sizeof(T);
        if (totalBytes > rem)
            return false;
        out.resize(count);
        if (!shuffled || count <= 1 || (sizeof(T) != 2 && sizeof(T) != 4)) {
            if (totalBytes)
                std::memcpy(out.data(), ptr, totalBytes);
        } else {
            auto* dst = reinterpret_cast<std::uint8_t*>(out.data());
            constexpr std::size_t kStride = sizeof(T);
            for (std::size_t j = 0; j < count; ++j) {
                for (std::size_t b = 0; b < kStride; ++b) {
                    dst[j * kStride + b] = ptr[b * count + j];
                }
            }
        }
        ptr += totalBytes;
        rem -= totalBytes;
        return true;
    }
};

} // namespace

struct OknnModel::Impl {
    std::uint32_t numTensors{};
    std::uint32_t inputId{};
    std::uint32_t outputId{};
    std::vector<Tensor> inits;
    std::vector<bool> isInit;
    std::vector<std::int32_t> lastUse;
    std::vector<Node> nodes;
    bool avx2{has_avx2_fma()};

    std::mutex runMutex;
    std::vector<Tensor> values;
    std::vector<float> im2colBuf;
    std::vector<std::vector<float>> f32Scratch;

    const Tensor& tensor(std::int32_t id) const { return isInit[id] ? inits[id] : values[id]; }
    static bool stopped(const std::atomic<bool>* cancel) noexcept {
        return cancel && cancel->load(std::memory_order_relaxed);
    }

    void allocF32(Tensor& t, std::size_t n) {
        if (t.f32.capacity() < n && !f32Scratch.empty()) {
            const std::size_t maxCap = std::max<std::size_t>(n * 4, 65536);
            std::size_t bestIdx = f32Scratch.size();
            std::size_t bestCap = std::numeric_limits<std::size_t>::max();
            for (std::size_t i = 0; i < f32Scratch.size(); ++i) {
                const std::size_t cap = f32Scratch[i].capacity();
                if (cap >= n && cap <= maxCap && cap < bestCap) {
                    bestCap = cap;
                    bestIdx = i;
                }
            }
            if (bestIdx < f32Scratch.size()) {
                t.f32 = std::move(f32Scratch[bestIdx]);
                if (bestIdx + 1 != f32Scratch.size())
                    f32Scratch[bestIdx] = std::move(f32Scratch.back());
                f32Scratch.pop_back();
            }
        }
        t.f32.resize(n);
    }

    void recycleTensor(Tensor& t) {
        constexpr std::size_t kMaxScratch = 6;
        if (t.f32.capacity() > 0) {
            if (f32Scratch.size() < kMaxScratch) {
                f32Scratch.push_back(std::move(t.f32));
            } else {
                std::size_t dropIdx = 0;
                std::size_t maxSeen = f32Scratch[0].capacity();
                for (std::size_t i = 1; i < f32Scratch.size(); ++i) {
                    if (f32Scratch[i].capacity() > maxSeen) {
                        maxSeen = f32Scratch[i].capacity();
                        dropIdx = i;
                    }
                }
                if (t.f32.capacity() < maxSeen)
                    f32Scratch[dropIdx] = std::move(t.f32);
            }
        }
        t.reset();
    }

    bool execConv(const Node& node, const std::atomic<bool>* cancel, std::string* err) {
        WorkerPool& pool = shared_worker_pool();
        const Tensor& x = tensor(node.inputs[0]);
        const Tensor& w = tensor(node.inputs[1]);
        const Tensor* b = (node.inputs.size() >= 3 && node.inputs[2] >= 0) ? &tensor(node.inputs[2]) : nullptr;
        if (x.dims.size() != 4 || w.dims.size() != 4 || node.ints.size() < 10) {
            if (err) *err = "Malformed Conv node";
            return false;
        }
        const int n = static_cast<int>(x.dims[0]);
        const int ic = static_cast<int>(x.dims[1]);
        const int ih = static_cast<int>(x.dims[2]);
        const int iw = static_cast<int>(x.dims[3]);
        const int oc = static_cast<int>(w.dims[0]);
        const int wc = static_cast<int>(w.dims[1]);
        const int kh = static_cast<int>(w.dims[2]);
        const int kw = static_cast<int>(w.dims[3]);
        const int group = static_cast<int>(node.ints[0]);
        const bool sameUpper = node.ints[1] != 0;
        const int sh = static_cast<int>(node.ints[2]);
        const int sw = static_cast<int>(node.ints[3]);
        const int dh = static_cast<int>(node.ints[4]);
        const int dw = static_cast<int>(node.ints[5]);
        int pt = static_cast<int>(node.ints[6]);
        int pl = static_cast<int>(node.ints[7]);
        int pb = static_cast<int>(node.ints[8]);
        int pr = static_cast<int>(node.ints[9]);
        const int effKh = (kh - 1) * dh + 1;
        const int effKw = (kw - 1) * dw + 1;
        int oh{}, ow{};
        if (sameUpper) {
            oh = (ih + sh - 1) / sh;
            ow = (iw + sw - 1) / sw;
            const int ph = std::max(0, (oh - 1) * sh + effKh - ih);
            const int pw = std::max(0, (ow - 1) * sw + effKw - iw);
            pt = ph / 2; pb = ph - pt;
            pl = pw / 2; pr = pw - pl;
        } else {
            oh = (ih + pt + pb - effKh) / sh + 1;
            ow = (iw + pl + pr - effKw) / sw + 1;
        }
        Tensor& y = values[node.outputs[0]];
        y.dtype = kF32;
        y.storage = kStoreF32;
        y.dims = {n, oc, oh, ow};
        allocF32(y, static_cast<std::size_t>(n) * oc * oh * ow);
        const float* biasPtr = b ? b->f32.data() : nullptr;

        if (n == 1 && group == ic && group == oc && wc == 1) {
            const float* wPtr = w.f32.data();
            if (avx2 && sh == 1 && sw == 1 && dh == 1 && dw == 1) {
                pool.run(oc, 4, [&](int c0, int c1) {
                    depthwiseConvS1Range_avx2(ic, ih, iw, oh, ow, kh, kw, pt, pl, x.f32.data(), wPtr, biasPtr,
                                              y.f32.data(), c0, c1);
                });
            } else {
                pool.run(oc, 4, [&](int c0, int c1) {
                    for (int c = c0; c < c1; ++c) {
                        if (stopped(cancel)) return;
                        const float bv = biasPtr ? biasPtr[c] : 0.f;
                        const float* wcPtr = wPtr + std::ptrdiff_t(c) * kh * kw;
                        const float* xcPtr = x.f32.data() + std::ptrdiff_t(c) * ih * iw;
                        float* ycPtr = y.f32.data() + std::ptrdiff_t(c) * oh * ow;
                        for (int oy = 0; oy < oh; ++oy) {
                            float* yRow = ycPtr + std::ptrdiff_t(oy) * ow;
                            for (int ox = 0; ox < ow; ++ox) yRow[ox] = bv;
                            for (int ky = 0; ky < kh; ++ky) {
                                const int iy = oy * sh - pt + ky * dh;
                                if (iy < 0 || iy >= ih) continue;
                                const float* xRow = xcPtr + std::ptrdiff_t(iy) * iw;
                                for (int kx = 0; kx < kw; ++kx) {
                                    const int kxOff = kx * dw - pl;
                                    const int num0 = -kxOff;
                                    const int num1 = iw - 1 - kxOff;
                                    const int ox0 = num0 <= 0 ? 0 : (num0 + sw - 1) / sw;
                                    const int ox1 = num1 < 0 ? 0 : std::min(ow, num1 / sw + 1);
                                    if (ox0 >= ox1) continue;
                                    const float wcVal = wcPtr[ky * kw + kx];
                                    for (int ox = ox0; ox < ox1; ++ox)
                                        yRow[ox] += wcVal * xRow[ox * sw + kxOff];
                                }
                            }
                        }
                    }
                });
            }
            return !stopped(cancel);
        }

        if (n == 1 && group == 1 && kh == 1 && kw == 1 && sh == 1 && sw == 1 && pt == 0 && pl == 0 && pb == 0 && pr == 0) {
            const int hw = oh * ow;
            if (w.storage == kStoreQ8Row) {
                pool.run(oc, 8, [&](int o0, int o1) {
                    gemm1x1Q8Range_avx2(oc, hw, ic, w.qData.data(), w.qScales.data(), x.f32.data(), biasPtr, y.f32.data(), o0, o1);
                });
            } else if (w.is_q4()) {
                const int gpr = static_cast<int>(w.qGroupsPerRow);
                const int gsz = static_cast<int>(w.qGroupSize);
                pool.run(oc, 8, [&](int o0, int o1) {
                    gemm1x1Q4Range_avx2(oc, hw, ic, gpr, gsz, w.q4Packed.data(), w.q4Scales.data(), x.f32.data(),
                                        biasPtr, y.f32.data(), o0, o1, avx2);
                });
            } else {
                pool.run(oc, 8, [&](int o0, int o1) {
                    gemm1x1F32Range(oc, hw, ic, w.f32.data(), x.f32.data(), biasPtr, y.f32.data(), hw, o0, o1);
                });
            }
            return !stopped(cancel);
        }

        const int icPerG = ic / group;
        const int ocPerG = oc / group;
        const int kDim = icPerG * kh * kw;
        const int hw = oh * ow;
        constexpr int kStrip = 256;

        for (int batch = 0; batch < n; ++batch) {
            const float* xBatch = x.f32.data() + std::ptrdiff_t(batch) * ic * ih * iw;
            float* yBatch = y.f32.data() + std::ptrdiff_t(batch) * oc * hw;
            for (int g = 0; g < group; ++g) {
                const float* xGrp = xBatch + std::ptrdiff_t(g) * icPerG * ih * iw;
                float* yGrp = yBatch + std::ptrdiff_t(g) * ocPerG * hw;
                const float* gBias = biasPtr ? biasPtr + g * ocPerG : nullptr;
                const std::ptrdiff_t wRowOff = std::ptrdiff_t(g) * ocPerG;

                if (dh == 1 && dw == 1) {
                    const int rowsPerTask = std::max(1, std::min(oh, std::max(1, kStrip / std::max(1, ow))));
                    const int numRowTasks = (oh + rowsPerTask - 1) / rowsPerTask;
                    const bool useQ8 = (w.storage == kStoreQ8Row);
                    const bool useQ4 = w.is_q4();
                    const int gpr = static_cast<int>(w.qGroupsPerRow);
                    const int gsz = static_cast<int>(w.qGroupSize);
                    const std::ptrdiff_t rowPacked = std::ptrdiff_t(gpr) * (gsz >> 1);
                    const std::int8_t* qW = useQ8 ? (w.qData.data() + wRowOff * kDim) : nullptr;
                    const float* sc = useQ8 ? (w.qScales.data() + wRowOff) : nullptr;
                    const std::uint8_t* q4W = useQ4 ? (w.q4Packed.data() + wRowOff * rowPacked) : nullptr;
                    const std::uint16_t* q4S = useQ4 ? (w.q4Scales.data() + wRowOff * gpr) : nullptr;
                    const float* fW = (!useQ8 && !useQ4) ? (w.f32.data() + wRowOff * kDim) : nullptr;
                    pool.run(numRowTasks, 1, [&](int t0, int t1) {
                        for (int t = t0; t < t1; ++t) {
                            if (stopped(cancel)) break;
                            const int oy0 = t * rowsPerTask;
                            const int oy1 = std::min(oh, oy0 + rowsPerTask);
                            const int rowsCnt = oy1 - oy0;
                            const int chunk = rowsCnt * ow;
                            g_tls.col.resize(std::size_t(kDim) * chunk);
                            for (int c = 0; c < icPerG; ++c) {
                                const float* xCh = xGrp + std::ptrdiff_t(c) * ih * iw;
                                for (int ky = 0; ky < kh; ++ky) {
                                    for (int kx = 0; kx < kw; ++kx) {
                                        const int kr = (c * kh + ky) * kw + kx;
                                        float* dstBase = g_tls.col.data() + std::ptrdiff_t(kr) * chunk;
                                        const int kxOff = kx - pl;
                                        const int num0 = -kxOff;
                                        const int num1 = iw - 1 - kxOff;
                                        const int ox0 = num0 <= 0 ? 0 : (num0 + sw - 1) / sw;
                                        const int ox1 = num1 < 0 ? 0 : std::min(ow, num1 / sw + 1);
                                        for (int r = 0; r < rowsCnt; ++r) {
                                            const int iy = (oy0 + r) * sh - pt + ky;
                                            float* dst = dstBase + std::ptrdiff_t(r) * ow;
                                            if (iy < 0 || iy >= ih || ox0 >= ox1) {
                                                std::fill_n(dst, ow, 0.f);
                                                continue;
                                            }
                                            if (ox0 > 0) std::fill_n(dst, ox0, 0.f);
                                            if (ox1 < ow) std::fill_n(dst + ox1, ow - ox1, 0.f);
                                            const float* xRow = xCh + std::ptrdiff_t(iy) * iw;
                                            if (sw == 1) {
                                                std::memcpy(dst + ox0, xRow + (ox0 + kxOff),
                                                            std::size_t(ox1 - ox0) * sizeof(float));
                                            } else {
                                                for (int ox = ox0; ox < ox1; ++ox)
                                                    dst[ox] = xRow[ox * sw + kxOff];
                                            }
                                        }
                                    }
                                }
                            }
                            g_tls.out.resize(std::size_t(ocPerG) * chunk);
                            if (useQ8) {
                                gemm1x1Q8Range_avx2(ocPerG, chunk, kDim, qW, sc, g_tls.col.data(), gBias, g_tls.out.data(), 0, ocPerG);
                            } else if (useQ4) {
                                gemm1x1Q4Range_avx2(ocPerG, chunk, kDim, gpr, gsz, q4W, q4S, g_tls.col.data(), gBias, g_tls.out.data(), 0, ocPerG, avx2);
                            } else {
                                gemm1x1F32Range(ocPerG, chunk, kDim, fW, g_tls.col.data(), gBias, g_tls.out.data(), chunk, 0, ocPerG);
                            }
                            for (int o = 0; o < ocPerG; ++o) {
                                std::memcpy(yGrp + std::ptrdiff_t(o) * hw + std::ptrdiff_t(oy0) * ow,
                                            g_tls.out.data() + std::ptrdiff_t(o) * chunk,
                                            std::size_t(chunk) * sizeof(float));
                            }
                        }
                    });
                } else {
                    im2colBuf.resize(std::size_t(kDim) * hw);
                    for (int oy = 0; oy < oh; ++oy) {
                        for (int ox = 0; ox < ow; ++ox) {
                            const int p = oy * ow + ox;
                            int kr = 0;
                            for (int c = 0; c < icPerG; ++c) {
                                const float* xc = xGrp + std::ptrdiff_t(c) * ih * iw;
                                for (int ky = 0; ky < kh; ++ky) {
                                    const int iy = oy * sh - pt + ky * dh;
                                    for (int kx = 0; kx < kw; ++kx) {
                                        const int ix = ox * sw - pl + kx * dw;
                                        im2colBuf[std::ptrdiff_t(kr) * hw + p] =
                                            (iy >= 0 && iy < ih && ix >= 0 && ix < iw) ? xc[iy * iw + ix] : 0.f;
                                        ++kr;
                                    }
                                }
                            }
                        }
                    }
                    if (w.storage == kStoreQ8Row) {
                        const std::int8_t* qW = w.qData.data() + wRowOff * kDim;
                        const float* sc = w.qScales.data() + wRowOff;
                        pool.run(ocPerG, 8, [&](int o0, int o1) {
                            gemm1x1Q8Range_avx2(ocPerG, hw, kDim, qW, sc, im2colBuf.data(), gBias, yGrp, o0, o1);
                        });
                    } else if (w.is_q4()) {
                        const int gpr = static_cast<int>(w.qGroupsPerRow);
                        const int gsz = static_cast<int>(w.qGroupSize);
                        const std::uint8_t* q4W = w.q4Packed.data() + wRowOff * gpr * (gsz >> 1);
                        const std::uint16_t* q4S = w.q4Scales.data() + wRowOff * gpr;
                        pool.run(ocPerG, 8, [&](int o0, int o1) {
                            gemm1x1Q4Range_avx2(ocPerG, hw, kDim, gpr, gsz, q4W, q4S, im2colBuf.data(), gBias, yGrp, o0, o1, avx2);
                        });
                    } else {
                        const float* fW = w.f32.data() + wRowOff * kDim;
                        pool.run(ocPerG, 8, [&](int o0, int o1) {
                            gemm1x1F32Range(ocPerG, hw, kDim, fW, im2colBuf.data(), gBias, yGrp, hw, o0, o1);
                        });
                    }
                }
            }
        }
        return !stopped(cancel);
    }

    bool execConvTranspose(const Node& node, const std::atomic<bool>* cancel, std::string* err) {
        WorkerPool& pool = shared_worker_pool();
        const Tensor& x = tensor(node.inputs[0]);
        const Tensor& w = tensor(node.inputs[1]);
        const Tensor* b = (node.inputs.size() >= 3 && node.inputs[2] >= 0) ? &tensor(node.inputs[2]) : nullptr;
        if (x.dims.size() != 4 || w.dims.size() != 4 || node.ints.size() < 9) {
            if (err) *err = "Malformed ConvTranspose";
            return false;
        }
        const int n = static_cast<int>(x.dims[0]), ic = static_cast<int>(x.dims[1]);
        const int ih = static_cast<int>(x.dims[2]), iw = static_cast<int>(x.dims[3]);
        const int group = static_cast<int>(node.ints[0]);
        const int oc = static_cast<int>(w.dims[1]) * group;
        const int kh = static_cast<int>(w.dims[2]), kw = static_cast<int>(w.dims[3]);
        const int sh = static_cast<int>(node.ints[1]), sw = static_cast<int>(node.ints[2]);
        const int dh = static_cast<int>(node.ints[3]), dw = static_cast<int>(node.ints[4]);
        const int pt = static_cast<int>(node.ints[5]), pl = static_cast<int>(node.ints[6]);
        const int pb = static_cast<int>(node.ints[7]), pr = static_cast<int>(node.ints[8]);
        const int oh = sh * (ih - 1) + (kh - 1) * dh + 1 - pt - pb;
        const int ow = sw * (iw - 1) + (kw - 1) * dw + 1 - pl - pr;
        Tensor& y = values[node.outputs[0]];
        y.dtype = kF32; y.storage = kStoreF32;
        y.dims = {n, oc, oh, ow};
        allocF32(y, static_cast<std::size_t>(n) * oc * oh * ow);
        const int icPerG = ic / group, ocPerG = oc / group;
        for (int batch = 0; batch < n; ++batch) {
            for (int g = 0; g < group; ++g) {
                pool.run(ocPerG, 1, [&](int o0, int o1) {
                    for (int ocIdx = o0; ocIdx < o1; ++ocIdx) {
                        if (stopped(cancel)) break;
                        const int cOut = g * ocPerG + ocIdx;
                        float* yPtr = y.f32.data() + (std::ptrdiff_t(batch) * oc + cOut) * oh * ow;
                        std::fill_n(yPtr, std::size_t(oh) * ow, b ? b->f32[cOut] : 0.f);
                        for (int icIdx = 0; icIdx < icPerG; ++icIdx) {
                            const int cIn = g * icPerG + icIdx;
                            const float* xPtr = x.f32.data() + (std::ptrdiff_t(batch) * ic + cIn) * ih * iw;
                            const float* wPtr = w.f32.data() + (std::ptrdiff_t(cIn) * ocPerG + ocIdx) * kh * kw;
                            for (int iy = 0; iy < ih; ++iy) {
                                const float* xRow = xPtr + std::ptrdiff_t(iy) * iw;
                                for (int ky = 0; ky < kh; ++ky) {
                                    const int oy = iy * sh - pt + ky * dh;
                                    if (oy < 0 || oy >= oh) continue;
                                    float* yRow = yPtr + std::ptrdiff_t(oy) * ow;
                                    for (int kx = 0; kx < kw; ++kx) {
                                        const float wVal = wPtr[ky * kw + kx];
                                        const int oxOff = kx * dw - pl;
                                        for (int ix = 0; ix < iw; ++ix) {
                                            const int ox = ix * sw + oxOff;
                                            if (ox >= 0 && ox < ow)
                                                yRow[ox] += xRow[ix] * wVal;
                                        }
                                    }
                                }
                            }
                        }
                    }
                });
            }
        }
        return !stopped(cancel);
    }

    bool execPool(const Node& node, bool isMax, std::string* err) {
        WorkerPool& pool = shared_worker_pool();
        const Tensor& x = tensor(node.inputs[0]);
        if (x.dims.size() != 4 || node.ints.size() < 10) {
            if (err) *err = "Malformed Pool";
            return false;
        }
        const int n = static_cast<int>(x.dims[0]), c = static_cast<int>(x.dims[1]);
        const int ih = static_cast<int>(x.dims[2]), iw = static_cast<int>(x.dims[3]);
        const bool sameUpper = isMax && node.ints[0] != 0;
        const bool countIncludePad = !isMax && node.ints[0] != 0;
        const int ceilMode = static_cast<int>(node.ints[1]);
        const int kh = static_cast<int>(node.ints[2]), kw = static_cast<int>(node.ints[3]);
        const int sh = static_cast<int>(node.ints[4]), sw = static_cast<int>(node.ints[5]);
        int pt = static_cast<int>(node.ints[6]), pl = static_cast<int>(node.ints[7]);
        int pb = static_cast<int>(node.ints[8]), pr = static_cast<int>(node.ints[9]);
        int oh{}, ow{};
        if (sameUpper) {
            oh = (ih + sh - 1) / sh; ow = (iw + sw - 1) / sw;
            const int ph = std::max(0, (oh - 1) * sh + kh - ih);
            const int pw = std::max(0, (ow - 1) * sw + kw - iw);
            pt = ph / 2; pb = ph - pt; pl = pw / 2; pr = pw - pl;
        } else if (ceilMode) {
            oh = (ih + pt + pb - kh + sh - 1) / sh + 1;
            ow = (iw + pl + pr - kw + sw - 1) / sw + 1;
        } else {
            oh = (ih + pt + pb - kh) / sh + 1;
            ow = (iw + pl + pr - kw) / sw + 1;
        }
        Tensor& y = values[node.outputs[0]];
        y.dtype = kF32; y.storage = kStoreF32;
        y.dims = {n, c, oh, ow};
        allocF32(y, static_cast<std::size_t>(n) * c * oh * ow);
        for (int b = 0; b < n; ++b) {
            pool.run(c, 4, [&](int c0, int c1) {
                for (int ch = c0; ch < c1; ++ch) {
                    const float* xp = x.f32.data() + (std::ptrdiff_t(b) * c + ch) * ih * iw;
                    float* yp = y.f32.data() + (std::ptrdiff_t(b) * c + ch) * oh * ow;
                    for (int oy = 0; oy < oh; ++oy) {
                        for (int ox = 0; ox < ow; ++ox) {
                            if (isMax) {
                                float best = -std::numeric_limits<float>::infinity();
                                for (int ky = 0; ky < kh; ++ky) {
                                    const int iy = oy * sh - pt + ky;
                                    if (iy < 0 || iy >= ih) continue;
                                    for (int kx = 0; kx < kw; ++kx) {
                                        const int ix = ox * sw - pl + kx;
                                        if (ix >= 0 && ix < iw) best = std::max(best, xp[iy * iw + ix]);
                                    }
                                }
                                yp[oy * ow + ox] = best;
                            } else {
                                float sum = 0.f; int cnt = 0;
                                for (int ky = 0; ky < kh; ++ky) {
                                    const int iy = oy * sh - pt + ky;
                                    for (int kx = 0; kx < kw; ++kx) {
                                        const int ix = ox * sw - pl + kx;
                                        if (iy >= 0 && iy < ih && ix >= 0 && ix < iw) { sum += xp[iy * iw + ix]; ++cnt; }
                                        else if (countIncludePad) ++cnt;
                                    }
                                }
                                yp[oy * ow + ox] = cnt > 0 ? sum / cnt : 0.f;
                            }
                        }
                    }
                }
            });
        }
        return true;
    }

    template <class Fn>
    static void evalBinary4D(const std::size_t od[4], const std::size_t as[4], const std::size_t bs[4],
                             const float* ap0, const float* bp0, float* yp0, Fn fn) {
        const std::size_t d0 = od[0], d1 = od[1], d2 = od[2], d3 = od[3];
        for (std::size_t i0 = 0; i0 < d0; ++i0)
            for (std::size_t i1 = 0; i1 < d1; ++i1)
                for (std::size_t i2 = 0; i2 < d2; ++i2) {
                    const float* ap = ap0 + i0 * as[0] + i1 * as[1] + i2 * as[2];
                    const float* bp = bp0 + i0 * bs[0] + i1 * bs[1] + i2 * bs[2];
                    float* yp = yp0 + ((i0 * d1 + i1) * d2 + i2) * d3;
                    for (std::size_t i3 = 0; i3 < d3; ++i3)
                        yp[i3] = fn(ap[i3 * as[3]], bp[i3 * bs[3]]);
                }
    }

    bool execBinary(const Node& node, Opcode op, std::string* err) {
        const Tensor& a = tensor(node.inputs[0]);
        const Tensor& b = tensor(node.inputs[1]);
        const int ar = static_cast<int>(a.dims.size()), br = static_cast<int>(b.dims.size());
        const int rank = std::max(ar, br);
        std::vector<std::int64_t> outDims(rank, 1), aDims(rank, 1), bDims(rank, 1);
        for (int i = 0; i < rank; ++i) {
            const int ai = ar - rank + i, bi = br - rank + i;
            aDims[i] = ai >= 0 ? a.dims[ai] : 1;
            bDims[i] = bi >= 0 ? b.dims[bi] : 1;
            if (aDims[i] != bDims[i] && aDims[i] != 1 && bDims[i] != 1) {
                if (err) *err = "Binary broadcast mismatch";
                return false;
            }
            outDims[i] = std::max(aDims[i], bDims[i]);
        }
        const std::size_t total = element_count(outDims);
        Tensor& y = values[node.outputs[0]];
        y.dims = outDims;
        y.dtype = (a.dtype == kI64 && b.dtype == kI64) ? kI64 : kF32;
        y.storage = (y.dtype == kI64) ? kStoreI64 : kStoreF32;

        if (y.dtype == kI64) {
            y.i64.resize(total);
            std::vector<std::size_t> aStr(rank, 0), bStr(rank, 0);
            std::size_t sa = 1, sb = 1;
            for (int i = rank - 1; i >= 0; --i) {
                aStr[i] = (aDims[i] == 1) ? 0 : sa;
                bStr[i] = (bDims[i] == 1) ? 0 : sb;
                sa *= static_cast<std::size_t>(aDims[i]);
                sb *= static_cast<std::size_t>(bDims[i]);
            }
            for (std::size_t idx = 0; idx < total; ++idx) {
                std::size_t rem = idx, ia = 0, ib = 0;
                for (int i = rank - 1; i >= 0; --i) {
                    const std::size_t d = static_cast<std::size_t>(outDims[i]);
                    const std::size_t c = rem % d;
                    rem /= d;
                    ia += c * aStr[i];
                    ib += c * bStr[i];
                }
                const std::int64_t av = a.i64[ia], bv = b.i64[ib];
                if (op == kOpAdd) y.i64[idx] = av + bv;
                else if (op == kOpSub) y.i64[idx] = av - bv;
                else if (op == kOpMul) y.i64[idx] = av * bv;
                else if (op == kOpDiv) y.i64[idx] = bv ? av / bv : 0;
                else y.i64[idx] = static_cast<std::int64_t>(std::pow(double(av), double(bv)));
            }
            return true;
        }

        allocF32(y, total);
        if (aDims == bDims) {
            const float* ap = a.f32.data();
            const float* bp = b.f32.data();
            float* yp = y.f32.data();
            if (op == kOpAdd) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] + bp[i]; }
            else if (op == kOpSub) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] - bp[i]; }
            else if (op == kOpMul) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] * bp[i]; }
            else if (op == kOpDiv) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] / bp[i]; }
            else { for (std::size_t i = 0; i < total; ++i) yp[i] = std::pow(ap[i], bp[i]); }
            return true;
        }
        if (b.numel() == 1) {
            const float* ap = a.f32.data();
            const float bv = b.f32[0];
            float* yp = y.f32.data();
            if (op == kOpAdd) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] + bv; }
            else if (op == kOpSub) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] - bv; }
            else if (op == kOpMul) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] * bv; }
            else if (op == kOpDiv) { for (std::size_t i = 0; i < total; ++i) yp[i] = ap[i] / bv; }
            else { for (std::size_t i = 0; i < total; ++i) yp[i] = std::pow(ap[i], bv); }
            return true;
        }
        if (rank <= 4) {
            std::size_t od[4]{1, 1, 1, 1}, as[4]{0, 0, 0, 0}, bs[4]{0, 0, 0, 0};
            std::size_t sa = 1, sb = 1;
            for (int i = 3; i >= 0; --i) {
                const int ri = i - (4 - rank);
                const std::size_t ad = ri >= 0 ? static_cast<std::size_t>(aDims[ri]) : 1;
                const std::size_t bd = ri >= 0 ? static_cast<std::size_t>(bDims[ri]) : 1;
                od[i] = ri >= 0 ? static_cast<std::size_t>(outDims[ri]) : 1;
                as[i] = (ad == 1) ? 0 : sa;
                bs[i] = (bd == 1) ? 0 : sb;
                sa *= ad;
                sb *= bd;
            }
            const float* ap = a.f32.data();
            const float* bp = b.f32.data();
            float* yp = y.f32.data();
            if (op == kOpAdd) evalBinary4D(od, as, bs, ap, bp, yp, [](float x, float z) { return x + z; });
            else if (op == kOpSub) evalBinary4D(od, as, bs, ap, bp, yp, [](float x, float z) { return x - z; });
            else if (op == kOpMul) evalBinary4D(od, as, bs, ap, bp, yp, [](float x, float z) { return x * z; });
            else if (op == kOpDiv) evalBinary4D(od, as, bs, ap, bp, yp, [](float x, float z) { return x / z; });
            else evalBinary4D(od, as, bs, ap, bp, yp, [](float x, float z) { return std::pow(x, z); });
            return true;
        }
        return false;
    }

    bool execSplit(const Node& node, std::string* err) {
        const Tensor& x = tensor(node.inputs[0]);
        const int rank = static_cast<int>(x.dims.size());
        int axis = node.ints.empty() ? 0 : static_cast<int>(node.ints[0]);
        if (axis < 0) axis += rank;
        if (axis < 0 || axis >= rank) {
            if (err) *err = "Split axis out of range";
            return false;
        }
        const std::size_t numOut = node.outputs.size();
        const std::int64_t totalAxis = x.dims[axis];
        std::vector<std::int64_t> splitLens;
        if (node.inputs.size() >= 2 && node.inputs[1] >= 0) {
            splitLens = tensor(node.inputs[1]).i64;
        } else if (node.ints.size() > 1) {
            for (std::size_t i = 1; i < node.ints.size(); ++i)
                splitLens.push_back(node.ints[i]);
        } else {
            std::int64_t base = (totalAxis + static_cast<std::int64_t>(numOut) - 1) / static_cast<std::int64_t>(numOut);
            std::int64_t rem = totalAxis;
            for (std::size_t i = 0; i < numOut; ++i) {
                std::int64_t chunk = std::min(base, std::max<std::int64_t>(0, rem));
                splitLens.push_back(chunk);
                rem -= chunk;
            }
        }
        if (splitLens.size() != numOut) {
            if (err) *err = "Split outputs count mismatch";
            return false;
        }
        std::size_t outer = 1, inner = 1;
        for (int i = 0; i < axis; ++i) outer *= static_cast<std::size_t>(x.dims[i]);
        for (int i = axis + 1; i < rank; ++i) inner *= static_cast<std::size_t>(x.dims[i]);

        for (std::size_t oi = 0; oi < numOut; ++oi) {
            Tensor& y = values[node.outputs[oi]];
            y.dtype = x.dtype;
            y.storage = x.dtype == kI64 ? kStoreI64 : kStoreF32;
            y.dims = x.dims;
            y.dims[axis] = splitLens[oi];
            const std::size_t total = element_count(y.dims);
            if (x.dtype == kI64) y.i64.resize(total);
            else allocF32(y, total);
        }

        const std::size_t inAxisStride = static_cast<std::size_t>(totalAxis) * inner;
        for (std::size_t o = 0; o < outer; ++o) {
            std::size_t srcOff = o * inAxisStride;
            for (std::size_t oi = 0; oi < numOut; ++oi) {
                const std::size_t chunk = static_cast<std::size_t>(splitLens[oi]) * inner;
                Tensor& y = values[node.outputs[oi]];
                if (x.dtype == kI64) {
                    std::memcpy(y.i64.data() + o * chunk, x.i64.data() + srcOff, chunk * sizeof(std::int64_t));
                } else {
                    std::memcpy(y.f32.data() + o * chunk, x.f32.data() + srcOff, chunk * sizeof(float));
                }
                srcOff += chunk;
            }
        }
        return true;
    }

    bool execNode(int nodeIdx, const Node& node, const std::atomic<bool>* cancel, std::string* err) {
        WorkerPool& pool = shared_worker_pool();
        switch (node.opcode) {
        case kOpConv: return execConv(node, cancel, err);
        case kOpConvTranspose: return execConvTranspose(node, cancel, err);
        case kOpMaxPool: return execPool(node, true, err);
        case kOpAveragePool: return execPool(node, false, err);
        case kOpGlobalAveragePool: {
            const Tensor& x = tensor(node.inputs[0]);
            const int n = static_cast<int>(x.dims[0]), c = static_cast<int>(x.dims[1]);
            const int hw = static_cast<int>(x.dims[2] * x.dims[3]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = {n, c, 1, 1};
            allocF32(y, static_cast<std::size_t>(n) * c);
            const float inv = hw > 0 ? 1.f / hw : 0.f;
            for (int i = 0; i < n * c; ++i) {
                const float* p = x.f32.data() + std::ptrdiff_t(i) * hw;
                float s = 0.f;
                for (int j = 0; j < hw; ++j) s += p[j];
                y.f32[i] = s * inv;
            }
            return true;
        }
        case kOpResize: {
            const Tensor& x = tensor(node.inputs[0]);
            const int n = static_cast<int>(x.dims[0]), c = static_cast<int>(x.dims[1]);
            const int ih = static_cast<int>(x.dims[2]), iw = static_cast<int>(x.dims[3]);
            int oh = ih, ow = iw;
            double sh = 1.0, sw = 1.0;
            if (node.inputs.size() >= 4 && node.inputs[3] >= 0 && tensor(node.inputs[3]).i64.size() == 4) {
                oh = static_cast<int>(tensor(node.inputs[3]).i64[2]);
                ow = static_cast<int>(tensor(node.inputs[3]).i64[3]);
                sh = double(oh) / ih; sw = double(ow) / iw;
            } else if (node.inputs.size() >= 3 && node.inputs[2] >= 0 && tensor(node.inputs[2]).f32.size() == 4) {
                sh = tensor(node.inputs[2]).f32[2];
                sw = tensor(node.inputs[2]).f32[3];
                oh = static_cast<int>(std::floor(ih * sh));
                ow = static_cast<int>(std::floor(iw * sw));
            }
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = {n, c, oh, ow};
            allocF32(y, static_cast<std::size_t>(n) * c * oh * ow);
            for (int b = 0; b < n * c; ++b) {
                const float* xp = x.f32.data() + std::ptrdiff_t(b) * ih * iw;
                float* yp = y.f32.data() + std::ptrdiff_t(b) * oh * ow;
                for (int oy = 0; oy < oh; ++oy) {
                    const int iy = std::clamp(static_cast<int>(std::floor(oy / sh)), 0, ih - 1);
                    for (int ox = 0; ox < ow; ++ox) {
                        const int ix = std::clamp(static_cast<int>(std::floor(ox / sw)), 0, iw - 1);
                        yp[oy * ow + ox] = xp[iy * iw + ix];
                    }
                }
            }
            return true;
        }
        case kOpMatMul: {
            const Tensor& a = tensor(node.inputs[0]);
            const Tensor& b = tensor(node.inputs[1]);
            const int ar = static_cast<int>(a.dims.size()), br = static_cast<int>(b.dims.size());
            const int outRank = std::max(ar, br);
            const int m = static_cast<int>(a.dims[ar - 2]), k = static_cast<int>(a.dims[ar - 1]);
            const int n = static_cast<int>(b.dims[br - 1]);
            std::vector<std::int64_t> outDims(outRank, 1), aBatch(outRank - 2, 1), bBatch(outRank - 2, 1);
            for (int i = 0; i < outRank - 2; ++i) {
                const int ai = ar - 2 - (outRank - 2 - i), bi = br - 2 - (outRank - 2 - i);
                aBatch[i] = ai >= 0 ? a.dims[ai] : 1;
                bBatch[i] = bi >= 0 ? b.dims[bi] : 1;
                outDims[i] = std::max(aBatch[i], bBatch[i]);
            }
            outDims[outRank - 2] = m; outDims[outRank - 1] = n;
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = outDims;
            allocF32(y, element_count(outDims));
            std::size_t batches = 1;
            for (int i = 0; i < outRank - 2; ++i) batches *= static_cast<std::size_t>(outDims[i]);
            const std::size_t aMat = std::size_t(m) * k, bMat = std::size_t(k) * n, cMat = std::size_t(m) * n;
            for (std::size_t idx = 0; idx < batches; ++idx) {
                std::size_t rem = idx, aIdx = 0, bIdx = 0, aMul = 1, bMul = 1;
                for (int i = outRank - 3; i >= 0; --i) {
                    const std::size_t coord = rem % static_cast<std::size_t>(outDims[i]);
                    rem /= static_cast<std::size_t>(outDims[i]);
                    aIdx += (aBatch[i] == 1 ? 0 : coord) * aMul;
                    bIdx += (bBatch[i] == 1 ? 0 : coord) * bMul;
                    aMul *= static_cast<std::size_t>(aBatch[i]);
                    bMul *= static_cast<std::size_t>(bBatch[i]);
                }
                const float* ap = a.f32.data() + aIdx * aMat;
                const float* bp = b.f32.data() + bIdx * bMat;
                float* cp = y.f32.data() + idx * cMat;
                pool.run(m, 16, [&](int r0, int r1) { matmulNNRange_avx2(m, n, k, ap, bp, cp, r0, r1); });
            }
            return true;
        }
        case kOpMatMulTransB: {
            const Tensor& a = tensor(node.inputs[0]);
            const Tensor& b = tensor(node.inputs[1]);
            const Tensor* bias = (node.inputs.size() >= 3 && node.inputs[2] >= 0) ? &tensor(node.inputs[2]) : nullptr;
            const int k = static_cast<int>(a.dims.back()), n = static_cast<int>(b.dims[0]);
            int rows = 1;
            for (std::size_t i = 0; i + 1 < a.dims.size(); ++i) rows *= static_cast<int>(a.dims[i]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = a.dims; y.dims.back() = n;
            allocF32(y, static_cast<std::size_t>(rows) * n);
            const float* biasPtr = bias ? bias->f32.data() : nullptr;
            const int nBlocks = (n + 3) / 4;
            if (b.storage == kStoreQ8Row) {
                pool.run(nBlocks, 8, [&](int b0, int b1) {
                    gemmRowQ8Range_avx2(rows, n, k, a.f32.data(), b.qData.data(), b.qScales.data(), biasPtr, y.f32.data(), b0 * 4, std::min(n, b1 * 4));
                });
            } else if (b.is_q4()) {
                const int gpr = static_cast<int>(b.qGroupsPerRow);
                const int gsz = static_cast<int>(b.qGroupSize);
                pool.run(nBlocks, 8, [&](int b0, int b1) {
                    gemmRowQ4Range_avx2(rows, n, k, gpr, gsz, a.f32.data(), b.q4Packed.data(), b.q4Scales.data(),
                                        biasPtr, y.f32.data(), b0 * 4, std::min(n, b1 * 4), avx2);
                });
            } else {
                pool.run(nBlocks, 8, [&](int b0, int b1) {
                    gemmRowF32Range(rows, n, k, a.f32.data(), b.f32.data(), biasPtr, y.f32.data(), b0 * 4, std::min(n, b1 * 4));
                });
            }
            return true;
        }
        case kOpAdd: case kOpSub: case kOpMul: case kOpDiv: case kOpPow:
            return execBinary(node, node.opcode, err);
        case kOpRelu: {
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            for (std::size_t i = 0; i < x.f32.size(); ++i) y.f32[i] = x.f32[i] > 0.f ? x.f32[i] : 0.f;
            return true;
        }
        case kOpSigmoid: {
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            const std::size_t n = x.f32.size();
            const float* xp = x.f32.data(); float* yp = y.f32.data();
            for (std::size_t i = 0; i < n; ++i) yp[i] = 1.f / (1.f + fast_exp(-xp[i]));
            return true;
        }
        case kOpHardSigmoid: {
            const float alpha = !node.floats.empty() ? node.floats[0] : 0.2f;
            const float beta = node.floats.size() > 1 ? node.floats[1] : 0.5f;
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            for (std::size_t i = 0; i < x.f32.size(); ++i)
                y.f32[i] = std::min(1.f, std::max(0.f, alpha * x.f32[i] + beta));
            return true;
        }
        case kOpSqrt: {
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            for (std::size_t i = 0; i < x.f32.size(); ++i) y.f32[i] = std::sqrt(x.f32[i]);
            return true;
        }
        case kOpErf: {
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            const std::size_t n = x.f32.size();
            const float* xp = x.f32.data(); float* yp = y.f32.data();
            pool.run(static_cast<int>(n), 16384, [&](int i0, int i1) {
                for (int i = i0; i < i1; ++i) yp[i] = fast_erf(xp[i]);
            });
            return true;
        }
        case kOpReduceMean: {
            const Tensor& x = tensor(node.inputs[0]);
            const int rank = static_cast<int>(x.dims.size());
            const bool keepdims = node.ints.empty() || node.ints[0] != 0;
            std::vector<bool> reduce(rank, false);
            for (std::size_t i = 1; i < node.ints.size(); ++i) {
                int ax = static_cast<int>(node.ints[i]);
                if (ax < 0) ax += rank;
                reduce[ax] = true;
            }
            if (node.ints.size() <= 1) std::fill(reduce.begin(), reduce.end(), true);
            std::vector<std::int64_t> keptDims, outDims;
            std::size_t reduceCount = 1;
            for (int i = 0; i < rank; ++i) {
                if (reduce[i]) {
                    reduceCount *= static_cast<std::size_t>(x.dims[i]);
                    if (keepdims) outDims.push_back(1);
                    keptDims.push_back(1);
                } else {
                    outDims.push_back(x.dims[i]);
                    keptDims.push_back(x.dims[i]);
                }
            }
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = outDims;
            const std::size_t outTotal = element_count(keptDims);
            allocF32(y, outTotal);
            std::fill_n(y.f32.data(), outTotal, 0.f);
            std::vector<std::size_t> outStr(rank, 0);
            std::size_t s = 1;
            for (int i = rank - 1; i >= 0; --i) {
                outStr[i] = reduce[i] ? 0 : s;
                s *= static_cast<std::size_t>(keptDims[i]);
            }
            const std::size_t inTotal = x.f32.size();
            for (std::size_t idx = 0; idx < inTotal; ++idx) {
                std::size_t rem = idx, oi = 0;
                for (int i = rank - 1; i >= 0; --i) {
                    const std::size_t d = static_cast<std::size_t>(x.dims[i]);
                    const std::size_t c = rem % d;
                    rem /= d;
                    oi += c * outStr[i];
                }
                y.f32[oi] += x.f32[idx];
            }
            const float inv = reduceCount > 0 ? 1.f / reduceCount : 0.f;
            for (float& v : y.f32) v *= inv;
            return true;
        }
        case kOpSoftmax: {
            const Tensor& x = tensor(node.inputs[0]);
            const int rank = static_cast<int>(x.dims.size());
            int axis = node.ints.empty() ? -1 : static_cast<int>(node.ints[0]);
            if (axis < 0) axis += rank;
            std::size_t outer = 1, inner = 1;
            const std::size_t dim = static_cast<std::size_t>(x.dims[axis]);
            for (int i = 0; i < axis; ++i) outer *= static_cast<std::size_t>(x.dims[i]);
            for (int i = axis + 1; i < rank; ++i) inner *= static_cast<std::size_t>(x.dims[i]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            for (std::size_t o = 0; o < outer; ++o) {
                for (std::size_t in = 0; in < inner; ++in) {
                    const std::size_t base = o * dim * inner + in;
                    float mx = -std::numeric_limits<float>::infinity();
                    for (std::size_t d = 0; d < dim; ++d) mx = std::max(mx, x.f32[base + d * inner]);
                    float sum = 0.f;
                    for (std::size_t d = 0; d < dim; ++d) {
                        const float e = fast_exp(x.f32[base + d * inner] - mx);
                        y.f32[base + d * inner] = e;
                        sum += e;
                    }
                    const float inv = 1.f / sum;
                    for (std::size_t d = 0; d < dim; ++d) y.f32[base + d * inner] *= inv;
                }
            }
            return true;
        }
        case kOpConcat: {
            const Tensor& first = tensor(node.inputs[0]);
            const int rank = static_cast<int>(first.dims.size());
            int axis = node.ints.empty() ? 0 : static_cast<int>(node.ints[0]);
            if (axis < 0) axis += rank;
            std::vector<std::int64_t> outDims = first.dims;
            outDims[axis] = 0;
            for (auto tid : node.inputs) outDims[axis] += tensor(tid).dims[axis];
            Tensor& y = values[node.outputs[0]];
            y.dtype = first.dtype;
            y.storage = first.dtype == kI64 ? kStoreI64 : kStoreF32;
            y.dims = outDims;
            std::size_t outer = 1, inner = 1;
            for (int i = 0; i < axis; ++i) outer *= static_cast<std::size_t>(outDims[i]);
            for (int i = axis + 1; i < rank; ++i) inner *= static_cast<std::size_t>(outDims[i]);
            const std::size_t total = element_count(outDims);
            if (y.dtype == kI64) {
                y.i64.resize(total);
                for (std::size_t o = 0; o < outer; ++o) {
                    std::size_t axOff = 0;
                    for (auto tid : node.inputs) {
                        const auto& src = tensor(tid);
                        const std::size_t chunk = static_cast<std::size_t>(src.dims[axis]) * inner;
                        std::memcpy(y.i64.data() + (o * static_cast<std::size_t>(outDims[axis]) * inner + axOff),
                                    src.i64.data() + o * chunk, chunk * sizeof(std::int64_t));
                        axOff += chunk;
                    }
                }
            } else {
                allocF32(y, total);
                for (std::size_t o = 0; o < outer; ++o) {
                    std::size_t axOff = 0;
                    for (auto tid : node.inputs) {
                        const auto& src = tensor(tid);
                        const std::size_t chunk = static_cast<std::size_t>(src.dims[axis]) * inner;
                        std::memcpy(y.f32.data() + (o * static_cast<std::size_t>(outDims[axis]) * inner + axOff),
                                    src.f32.data() + o * chunk, chunk * sizeof(float));
                        axOff += chunk;
                    }
                }
            }
            return true;
        }
        case kOpReshape: {
            const int inId = node.inputs[0];
            const Tensor& x = tensor(inId);
            const Tensor& s = tensor(node.inputs[1]);
            const bool allowZero = !node.ints.empty() && node.ints[0] != 0;
            std::vector<std::int64_t> outDims = s.i64;
            int negIdx = -1; std::int64_t known = 1;
            const std::int64_t total = static_cast<std::int64_t>(x.numel());
            for (int i = 0; i < static_cast<int>(outDims.size()); ++i) {
                if (outDims[i] == 0 && !allowZero) outDims[i] = x.dims[i];
                if (outDims[i] == -1) negIdx = i;
                else known *= outDims[i];
            }
            if (negIdx >= 0 && known > 0) outDims[negIdx] = total / known;
            Tensor& y = values[node.outputs[0]];
            y.dtype = x.dtype; y.storage = x.storage; y.dims = std::move(outDims);
            if (x.dtype == kI64) y.i64 = x.i64;
            else if (inId >= 0 && !isInit[inId] && lastUse[inId] == nodeIdx && inId != static_cast<int>(node.outputs[0]))
                y.f32 = std::move(values[inId].f32);
            else {
                allocF32(y, x.f32.size());
                std::memcpy(y.f32.data(), x.f32.data(), x.f32.size() * sizeof(float));
            }
            return true;
        }
        case kOpTranspose: {
            const Tensor& x = tensor(node.inputs[0]);
            const int rank = static_cast<int>(x.dims.size());
            std::vector<int> perm(rank);
            for (int i = 0; i < rank; ++i) perm[i] = node.ints.empty() ? (rank - 1 - i) : static_cast<int>(node.ints[i]);
            std::vector<std::int64_t> outDims(rank);
            std::vector<std::size_t> inStr(rank, 1), outToIn(rank);
            for (int i = rank - 2; i >= 0; --i) inStr[i] = inStr[i + 1] * static_cast<std::size_t>(x.dims[i + 1]);
            for (int i = 0; i < rank; ++i) { outDims[i] = x.dims[perm[i]]; outToIn[i] = inStr[perm[i]]; }
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = outDims;
            const std::size_t total = x.f32.size();
            allocF32(y, total);
            for (std::size_t idx = 0; idx < total; ++idx) {
                std::size_t rem = idx, ii = 0;
                for (int i = rank - 1; i >= 0; --i) {
                    const std::size_t d = static_cast<std::size_t>(outDims[i]);
                    const std::size_t c = rem % d;
                    rem /= d;
                    ii += c * outToIn[i];
                }
                y.f32[idx] = x.f32[ii];
            }
            return true;
        }
        case kOpSqueeze: {
            const int inId = node.inputs[0];
            const Tensor& x = tensor(inId);
            const int rank = static_cast<int>(x.dims.size());
            std::vector<bool> drop(rank, false);
            const auto& axes = (node.inputs.size() >= 2 && node.inputs[1] >= 0) ? tensor(node.inputs[1]).i64 : node.ints;
            if (axes.empty()) {
                for (int i = 0; i < rank; ++i) if (x.dims[i] == 1) drop[i] = true;
            } else {
                for (auto a : axes) {
                    int ax = static_cast<int>(a);
                    if (ax < 0) ax += rank;
                    if (ax >= 0 && ax < rank) drop[ax] = true;
                }
            }
            Tensor& y = values[node.outputs[0]];
            y.dtype = x.dtype; y.storage = x.storage; y.dims.clear();
            for (int i = 0; i < rank; ++i) if (!drop[i]) y.dims.push_back(x.dims[i]);
            if (x.dtype == kI64) y.i64 = x.i64;
            else if (inId >= 0 && !isInit[inId] && lastUse[inId] == nodeIdx && inId != static_cast<int>(node.outputs[0]))
                y.f32 = std::move(values[inId].f32);
            else { allocF32(y, x.f32.size()); std::memcpy(y.f32.data(), x.f32.data(), x.f32.size() * sizeof(float)); }
            return true;
        }
        case kOpUnsqueeze: {
            const int inId = node.inputs[0];
            const Tensor& x = tensor(inId);
            const auto& axes = (node.inputs.size() >= 2 && node.inputs[1] >= 0) ? tensor(node.inputs[1]).i64 : node.ints;
            const int outRank = static_cast<int>(x.dims.size() + axes.size());
            std::vector<bool> insert(outRank, false);
            for (auto a : axes) {
                int ax = static_cast<int>(a);
                if (ax < 0) ax += outRank;
                if (ax >= 0 && ax < outRank) insert[ax] = true;
            }
            Tensor& y = values[node.outputs[0]];
            y.dtype = x.dtype; y.storage = x.storage; y.dims.resize(outRank);
            std::size_t xi = 0;
            for (int i = 0; i < outRank; ++i) y.dims[i] = insert[i] ? 1 : x.dims[xi++];
            if (x.dtype == kI64) y.i64 = x.i64;
            else if (inId >= 0 && !isInit[inId] && lastUse[inId] == nodeIdx && inId != static_cast<int>(node.outputs[0]))
                y.f32 = std::move(values[inId].f32);
            else { allocF32(y, x.f32.size()); std::memcpy(y.f32.data(), x.f32.data(), x.f32.size() * sizeof(float)); }
            return true;
        }
        case kOpSlice: {
            const Tensor& x = tensor(node.inputs[0]);
            const int rank = static_cast<int>(x.dims.size());
            const auto& startsIn = tensor(node.inputs[1]).i64;
            const auto& endsIn = tensor(node.inputs[2]).i64;
            std::vector<std::int64_t> axes, steps(startsIn.size(), 1);
            if (node.inputs.size() >= 4 && node.inputs[3] >= 0) axes = tensor(node.inputs[3]).i64;
            else for (std::size_t i = 0; i < startsIn.size(); ++i) axes.push_back(static_cast<std::int64_t>(i));
            if (node.inputs.size() >= 5 && node.inputs[4] >= 0) steps = tensor(node.inputs[4]).i64;

            std::vector<std::int64_t> begin(rank, 0), step(rank, 1), outDims = x.dims;
            for (std::size_t i = 0; i < axes.size(); ++i) {
                int ax = static_cast<int>(axes[i]);
                if (ax < 0) ax += rank;
                const std::int64_t dim = x.dims[ax];
                std::int64_t st = steps[i], s = startsIn[i], e = endsIn[i];
                if (s < 0) s += dim;
                if (e < 0) e += dim;
                if (st > 0) {
                    s = std::clamp<std::int64_t>(s, 0, dim);
                    e = std::clamp<std::int64_t>(e, 0, dim);
                    outDims[ax] = e > s ? (e - s + st - 1) / st : 0;
                } else {
                    s = std::clamp<std::int64_t>(s, 0, dim - 1);
                    e = std::clamp<std::int64_t>(e, -1, dim - 1);
                    outDims[ax] = s > e ? (s - e - st - 1) / (-st) : 0;
                }
                begin[ax] = s; step[ax] = st;
            }
            Tensor& y = values[node.outputs[0]];
            y.dtype = x.dtype; y.storage = x.storage; y.dims = outDims;
            std::vector<std::size_t> inStr(rank, 1);
            for (int i = rank - 2; i >= 0; --i) inStr[i] = inStr[i + 1] * static_cast<std::size_t>(x.dims[i + 1]);
            const std::size_t total = element_count(outDims);
            if (x.dtype == kI64) y.i64.resize(total);
            else allocF32(y, total);
            for (std::size_t idx = 0; idx < total; ++idx) {
                std::size_t rem = idx, ii = 0;
                for (int i = rank - 1; i >= 0; --i) {
                    const std::size_t d = static_cast<std::size_t>(outDims[i]);
                    const std::size_t c = rem % d;
                    rem /= d;
                    ii += static_cast<std::size_t>(begin[i] + static_cast<std::int64_t>(c) * step[i]) * inStr[i];
                }
                if (x.dtype == kI64) y.i64[idx] = x.i64[ii];
                else y.f32[idx] = x.f32[ii];
            }
            return true;
        }
        case kOpShape: {
            const Tensor& x = tensor(node.inputs[0]);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kI64; y.storage = kStoreI64;
            y.dims = {static_cast<std::int64_t>(x.dims.size())};
            y.i64 = x.dims;
            return true;
        }
        case kOpBatchNorm: {
            const Tensor& x = tensor(node.inputs[0]);
            const Tensor& gamma = tensor(node.inputs[1]);
            const Tensor& beta = tensor(node.inputs[2]);
            const Tensor& mean = tensor(node.inputs[3]);
            const Tensor& var = tensor(node.inputs[4]);
            const float eps = node.floats.empty() ? 1e-5f : node.floats[0];
            const int n = static_cast<int>(x.dims[0]), c = static_cast<int>(x.dims[1]);
            const std::size_t hw = x.numel() / (std::size_t(n) * c);
            Tensor& y = values[node.outputs[0]];
            y.dtype = kF32; y.storage = kStoreF32; y.dims = x.dims;
            allocF32(y, x.f32.size());
            for (int b = 0; b < n; ++b) {
                for (int ch = 0; ch < c; ++ch) {
                    const float sc = gamma.f32[ch] / std::sqrt(var.f32[ch] + eps);
                    const float sh = beta.f32[ch] - mean.f32[ch] * sc;
                    const float* xp = x.f32.data() + (std::ptrdiff_t(b) * c + ch) * hw;
                    float* yp = y.f32.data() + (std::ptrdiff_t(b) * c + ch) * hw;
                    for (std::size_t i = 0; i < hw; ++i) yp[i] = xp[i] * sc + sh;
                }
            }
            return true;
        }
        case kOpSplit:
            return execSplit(node, err);
        default:
            if (err) *err = "Unknown opcode in .oknn";
            return false;
        }
    }
};

OknnModel::OknnModel() = default;
OknnModel::~OknnModel() = default;

void OknnModel::unload() noexcept {
    if (impl_) {
        impl_.reset();
        _heapmin();
    }
}

bool OknnModel::is_loaded() const noexcept {
    return impl_ != nullptr;
}

bool OknnModel::load_file(const std::filesystem::path& path, std::string* error_out) {
    unload();
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error_out) *error_out = "Cannot open .oknn file";
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 16 || sz.QuadPart > 512LL * 1024 * 1024) {
        CloseHandle(h);
        if (error_out) *error_out = "Invalid .oknn size";
        return false;
    }
    HANDLE hMap = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hMap) {
        CloseHandle(h);
        if (error_out) *error_out = "CreateFileMappingW failed on .oknn";
        return false;
    }
    const auto* view = static_cast<const std::uint8_t*>(MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0));
    if (!view) {
        CloseHandle(hMap);
        CloseHandle(h);
        if (error_out) *error_out = "MapViewOfFile failed on .oknn";
        return false;
    }
    const bool ok = load_memory(view, static_cast<std::size_t>(sz.QuadPart), error_out);
    UnmapViewOfFile(view);
    CloseHandle(hMap);
    CloseHandle(h);
    return ok;
}

bool OknnModel::load_memory(const std::uint8_t* bytes, std::size_t size, std::string* error_out) {
    unload();
    std::vector<std::uint8_t> inflated;
    bool byteShuffled = false;

    if (size >= 15 && std::memcmp(bytes, kMagicL, 8) == 0) {
        std::uint32_t raw_sz = 0;
        std::memcpy(&raw_sz, bytes + 8, sizeof(raw_sz));
        const std::uint8_t flags = bytes[12];
        const std::uint8_t prop0 = bytes[13];
        if (raw_sz < 24 || raw_sz > 512u * 1024u * 1024u ||
            !lzma1_decompress(prop0, bytes + 14, size - 14, inflated, raw_sz) || inflated.size() != raw_sz) {
            if (error_out) *error_out = "Corrupt LZMA .oknn (OKAPNL01)";
            return false;
        }
        byteShuffled = (flags & 0x01u) != 0;
        bytes = inflated.data();
        size = inflated.size();
    } else if (size >= 12 && std::memcmp(bytes, kMagicZ, 8) == 0) {
        std::uint32_t raw_sz = 0;
        std::memcpy(&raw_sz, bytes + 8, sizeof(raw_sz));
        if (raw_sz < 24 || raw_sz > 512u * 1024u * 1024u ||
            !zlib_decompress(bytes + 12, size - 12, inflated, raw_sz) || inflated.size() != raw_sz) {
            if (error_out) *error_out = "Corrupt compressed .oknn (OKAPNZ01)";
            return false;
        }
        bytes = inflated.data();
        size = inflated.size();
    }

    ByteReader rd{bytes, size};
    char magic[8]{};
    if (!rd.readRaw(magic, 8) || std::memcmp(magic, kMagic, 8) != 0) {
        if (error_out) *error_out = "Bad .oknn magic";
        return false;
    }
    auto m = std::make_unique<Impl>();
    std::uint32_t numNodes = 0, numInits = 0;
    if (!rd.read(m->numTensors) || !rd.read(m->inputId) || !rd.read(m->outputId) || !rd.read(numNodes) || !rd.read(numInits)) {
        if (error_out) *error_out = "Truncated .oknn header";
        return false;
    }
    if (!m->numTensors || m->inputId >= m->numTensors || m->outputId >= m->numTensors) {
        if (error_out) *error_out = "Invalid tensor IDs in .oknn";
        return false;
    }
    m->inits.resize(m->numTensors);
    m->isInit.assign(m->numTensors, false);
    for (std::uint32_t i = 0; i < numInits; ++i) {
        std::uint32_t tid = 0;
        std::uint8_t dt = 0, st = 0, rank = 0, pad = 0;
        if (!rd.read(tid) || !rd.read(dt) || !rd.read(st) || !rd.read(rank) || !rd.read(pad) || tid >= m->numTensors)
            return false;
        Tensor t;
        t.dtype = static_cast<DType>(dt);
        t.storage = static_cast<Storage>(st);
        if (!rd.readVec(t.dims, rank))
            return false;
        const std::size_t n = t.numel();
        if (st == kStoreF32) {
            if (!rd.readVecShuffled(t.f32, n, byteShuffled)) return false;
        } else if (st == kStoreF16) {
            std::vector<std::uint16_t> u16;
            if (!rd.readVecShuffled(u16, n, byteShuffled)) return false;
            t.f32.resize(n);
            for (std::size_t j = 0; j < n; ++j) t.f32[j] = fp16_to_fp32(u16[j]);
            t.storage = kStoreF32;
        } else if (st == kStoreQ8Row) {
            if (!rd.read(t.qRows) || !rd.read(t.qCols) || std::size_t(t.qRows) * t.qCols != n ||
                !rd.readVecShuffled(t.qScales, t.qRows, byteShuffled) || !rd.readVec(t.qData, n))
                return false;
        } else if (st == kStoreQ4Group || st == kStoreQ4Group64) {
            if (!rd.read(t.qRows) || !rd.read(t.qCols) || std::size_t(t.qRows) * t.qCols != n)
                return false;
            t.qGroupSize = (st == kStoreQ4Group64) ? 64u : 32u;
            t.qGroupsPerRow = (t.qCols + t.qGroupSize - 1u) / t.qGroupSize;
            const std::size_t totalGroups = static_cast<std::size_t>(t.qRows) * t.qGroupsPerRow;
            const std::size_t packedBytesPerGroup = t.qGroupSize >> 1;
            if (!rd.readVecShuffled(t.q4Scales, totalGroups, byteShuffled) ||
                !rd.readVec(t.q4Packed, totalGroups * packedBytesPerGroup))
                return false;
        } else if (st == kStoreI64) {
            if (!rd.readVec(t.i64, n)) return false;
        } else {
            return false;
        }
        m->inits[tid] = std::move(t);
        m->isInit[tid] = true;
    }
    if (!rd.readVec(m->lastUse, m->numTensors))
        return false;
    m->nodes.resize(numNodes);
    for (std::uint32_t i = 0; i < numNodes; ++i) {
        std::uint8_t op = 0, ni = 0, no = 0, nint = 0, nf = 0;
        if (!rd.read(op) || !rd.read(ni) || !rd.read(no) || !rd.read(nint) || !rd.read(nf))
            return false;
        Node& node = m->nodes[i];
        node.opcode = static_cast<Opcode>(op);
        if (!rd.readVec(node.inputs, ni) || !rd.readVec(node.outputs, no) || !rd.readVec(node.ints, nint) ||
            !rd.readVec(node.floats, nf))
            return false;
    }
    if (rd.rem != 0) {
        if (error_out) *error_out = "Trailing bytes in .oknn";
        return false;
    }
    std::vector<std::uint8_t>().swap(inflated);
    _heapmin();
    impl_ = std::move(m);
    return true;
}

bool OknnModel::run(const float* input, int n, int c, int h, int w, OknnOutput& out,
                    const std::atomic<bool>* cancel, std::string* error_out) {
    if (!impl_ || !input || n <= 0 || c <= 0 || h <= 0 || w <= 0) {
        if (error_out) *error_out = "Model not loaded or invalid input shape";
        return false;
    }
    std::lock_guard<std::mutex> modelLock(impl_->runMutex);
    std::lock_guard<std::mutex> poolLock(shared_worker_pool().exec_mutex());

    struct RunCleanupGuard {
        Impl* imp;
        ~RunCleanupGuard() noexcept {
            std::vector<Tensor>().swap(imp->values);
            std::vector<std::vector<float>>().swap(imp->f32Scratch);
            std::vector<float>().swap(imp->im2colBuf);
            shared_worker_pool().trim_all_tls();
            _heapmin();
        }
    } cleanup{impl_.get()};

    impl_->values.resize(impl_->numTensors);
    Tensor& in = impl_->values[impl_->inputId];
    in.dtype = kF32;
    in.storage = kStoreF32;
    in.dims = {n, c, h, w};
    const std::size_t inCount = static_cast<std::size_t>(n) * c * h * w;
    impl_->allocF32(in, inCount);
    std::memcpy(in.f32.data(), input, inCount * sizeof(float));

    const int totalNodes = static_cast<int>(impl_->nodes.size());
    for (int ni = 0; ni < totalNodes; ++ni) {
        if (Impl::stopped(cancel))
            return false;
        const Node& node = impl_->nodes[ni];
        if (!impl_->execNode(ni, node, cancel, error_out))
            return false;
        for (const auto inp : node.inputs) {
            if (inp >= 0 && !impl_->isInit[inp] && impl_->lastUse[inp] == ni)
                impl_->recycleTensor(impl_->values[inp]);
        }
    }
    Tensor& res = impl_->values[impl_->outputId];
    out.dims = std::move(res.dims);
    out.data = std::move(res.f32);
    return true;
}

} // namespace okef
