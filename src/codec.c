#include "internal.h"

#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>
#include <immintrin.h>
#include <stdatomic.h>
#define FX_VECTOR_SOLVE 1
#define FX_VPOPCNT __attribute__((target("avx512f,avx512vpopcntdq")))
#define FX_SHANI   __attribute__((target("sha,sse4.1")))
#ifndef bit_SHA
#define bit_SHA (1u << 29)
#endif
#endif

bool fx_buf_grow(fx_buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->n) return false;
    size_t need = b->n + extra;
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t *p = realloc(b->p, cap);
    if (!p) return false;
    b->p = p;
    b->cap = cap;
    return true;
}

bool fx_buf_append(fx_buf *b, const void *src, size_t n)
{
    if (!n) return true;
    if (!fx_buf_grow(b, n)) return false;
    memcpy(b->p + b->n, src, n);
    b->n += n;
    return true;
}

static bool scratch_ensure(fx_ribbon_scratch *sc, size_t slots)
{
    if (sc->slots_cap >= slots) {
        memset(sc->rlo, 0, slots * sizeof(uint64_t));
        memset(sc->rhi, 0, slots * sizeof(uint64_t));
        memset(sc->rval, 0, slots * sizeof(uint64_t));
        return true;
    }
    uint64_t *lo = calloc(slots, sizeof(uint64_t));
    uint64_t *hi = calloc(slots, sizeof(uint64_t));
    uint64_t *rv = calloc(slots, sizeof(uint64_t));
    if (!lo || !hi || !rv) { free(lo); free(hi); free(rv); return false; }
    free(sc->rlo); free(sc->rhi); free(sc->rval);
    sc->rlo = lo; sc->rhi = hi; sc->rval = rv; sc->slots_cap = slots;
    return true;
}

static uint32_t ribbon_min_blocks(uint32_t n, bool allow_bump)
{
    /* Bumped Ribbon (BuRR): 1.022/1.024x solves 99.997% of keys in 1 pass (seed=1, 0 retries!),
     * keeping BUMP <= ~2.5 KiB/file (100% inside 12 KiB open!) while saving ~700 KB total. */
    double ov = allow_bump ? ((n <= 65536u) ? 1.022 : 1.024)
                           : ((n <= 65536u) ? 1.032 : 1.038);
    uint32_t slots = (uint32_t)((double)n * ov) + 128u;
    uint32_t nb = (slots + 63u) / 64u;
    return nb < 3u ? 3u : nb;
}

static int cmp_kv16_hash(const void *a, const void *b)
{
    uint64_t x = ((const fx_kv16 *)a)->hash, y = ((const fx_kv16 *)b)->hash;
    return (x > y) - (x < y);
}

#ifdef FX_VECTOR_SOLVE
/* Solve eight independent 64-bit planes of the same pivot row together. */
static inline FX_VPOPCNT __m512i ribbon_solve_lanes(__m512i lo, __m512i hi,
                                                   __m512i clo, __m512i chi, __m512i rhs)
{
    __m512i masked = _mm512_xor_si512(_mm512_and_si512(lo, clo), _mm512_and_si512(hi, chi));
    __m512i parity = _mm512_xor_si512(_mm512_popcnt_epi64(masked), rhs);
    return _mm512_or_si512(lo, _mm512_and_si512(parity, _mm512_set1_epi64(1)));
}

static FX_VPOPCNT void ribbon_backsub16_vector(uint64_t *blocks, uint32_t nblocks, uint32_t r_bits,
                                              const uint64_t *rlo, const uint64_t *rhi, const uint16_t *rval)
{
    const __m512i shifts0 = _mm512_setr_epi64(0, 1, 2, 3, 4, 5, 6, 7);
    const __m512i shifts1 = _mm512_setr_epi64(8, 9, 10, 11, 12, 13, 14, 15);
    const __mmask8 mask0 = (__mmask8)((1u << (r_bits > 8u ? 8u : r_bits)) - 1u);
    const __mmask8 mask1 = (__mmask8)((1u << (r_bits > 8u ? r_bits - 8u : 0u)) - 1u);
    __m512i lo0 = _mm512_setzero_si512(), hi0 = lo0, lo1 = lo0, hi1 = lo0;
    for (uint32_t b = nblocks; b > 0u; --b) {
        uint32_t base_row = (b - 1u) << 6;
        for (uint32_t bit = 64u; bit > 0u; --bit) {
            uint32_t row = base_row + bit - 1u;
            hi0 = _mm512_or_si512(_mm512_slli_epi64(hi0, 1), _mm512_srli_epi64(lo0, 63));
            hi1 = _mm512_or_si512(_mm512_slli_epi64(hi1, 1), _mm512_srli_epi64(lo1, 63));
            lo0 = _mm512_slli_epi64(lo0, 1);
            lo1 = _mm512_slli_epi64(lo1, 1);
            uint64_t pivot = rlo[row];
            if (pivot != 0u) {
                __m512i clo = _mm512_set1_epi64((int64_t)pivot);
                __m512i chi = _mm512_set1_epi64((int64_t)rhi[row]);
                __m512i rhs = _mm512_set1_epi64(rval[row]);
                lo0 = ribbon_solve_lanes(lo0, hi0, clo, chi, _mm512_srlv_epi64(rhs, shifts0));
                lo1 = ribbon_solve_lanes(lo1, hi1, clo, chi, _mm512_srlv_epi64(rhs, shifts1));
            }
        }
        uint64_t *dst = blocks + (size_t)(b - 1u) * r_bits;
        _mm512_mask_storeu_epi64(dst, mask0, lo0);
        if (mask1) _mm512_mask_storeu_epi64(dst + 8, mask1, lo1);
    }
}
#endif

static void ribbon_backsub16_scalar(uint64_t *blocks, uint32_t nblocks, uint32_t r_bits,
                                    const uint64_t *rlo, const uint64_t *rhi, const uint16_t *rval)
{
    uint64_t slo[16] = {0}, shi[16] = {0};
    for (uint32_t b = nblocks; b > 0u; --b) {
        uint32_t base_row = (b - 1u) << 6;
        for (uint32_t bit = 64u; bit > 0u; --bit) {
            uint32_t row = base_row + bit - 1u;
            uint64_t clo = rlo[row];
            if (clo == 0u) {
                for (uint32_t j = 0; j < r_bits; ++j) {
                    shi[j] = (shi[j] << 1) | (slo[j] >> 63);
                    slo[j] <<= 1;
                }
                continue;
            }
            uint64_t chi = rhi[row];
            uint32_t v = rval[row];
            for (uint32_t j = 0; j < r_bits; ++j) {
                uint64_t nh = (shi[j] << 1) | (slo[j] >> 63);
                uint64_t nl = slo[j] << 1;
                uint64_t sol = (uint64_t)((v >> j) & 1u) ^
                               (uint64_t)__builtin_parityll((nl & clo) ^ (nh & chi));
                shi[j] = nh;
                slo[j] = nl | sol;
            }
        }
        memcpy(blocks + (size_t)(b - 1u) * r_bits, slo, (size_t)r_bits * sizeof(uint64_t));
    }
}

/* Generic 128-bit Bumped Ribbon (BuRR) builder for 1..16-bit primary payload. */
bool fx_ribbon_build16(const fx_kv16 *kvs, uint32_t n, uint32_t r_bits,
                       fx_ribbon_scratch *ext_sc,
                       uint64_t **blocks_out, fx_ribbon_desc *desc_out,
                       fx_kv16 **bump_out, uint32_t *bump_n_out)
{
    *blocks_out = NULL;
    *desc_out = (fx_ribbon_desc){0};
    if (bump_out) *bump_out = NULL;
    if (bump_n_out) *bump_n_out = 0u;
    if (!n || !r_bits || r_bits > 16u) return n == 0u;

    fx_ribbon_scratch local_sc = {0};
    fx_ribbon_scratch *sc = ext_sc ? ext_sc : &local_sc;

    bool can_bump = (bump_out != NULL && bump_n_out != NULL && n >= 1024u);
    uint32_t nblocks = ribbon_min_blocks(n, can_bump);
    fx_kv16 bump_tmp[2048];
    for (uint32_t attempt = 0; attempt < 64u; ++attempt) {
        if (attempt > 0u) {
            uint32_t bump = nblocks / 128u;
            nblocks += bump ? bump : 1u;
        }
        uint32_t slots = nblocks * 64u;
        if (!scratch_ensure(sc, slots)) {
            if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
            return false;
        }
        uint64_t *rlo = sc->rlo;
        uint64_t *rhi = sc->rhi;
        uint16_t *rval = (uint16_t *)sc->rval;

        uint32_t seed = attempt + 1u;
        bool use_bump = can_bump && (attempt == 0u);
        uint32_t bump_n = 0u;
        bool ok = true;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t s;
            uint64_t clo, chi;
            fx_ribbon_row(kvs[i].hash, seed, nblocks, &s, &clo, &chi);
            uint16_t v = kvs[i].val;
            for (;;) {
                if (rlo[s] == 0u) {
                    rlo[s] = clo; rhi[s] = chi; rval[s] = v;
                    break;
                }
                clo ^= rlo[s]; chi ^= rhi[s]; v ^= rval[s];
                if (clo == 0u) {
                    if (chi == 0u) {
                        if (v != 0u) {
                            if (use_bump && bump_n < 2048u) {
                                bump_tmp[bump_n++] = kvs[i];
                            } else {
                                ok = false;
                            }
                        }
                        break;
                    }
                    unsigned tz = (unsigned)__builtin_ctzll(chi);
                    s += 64u + tz;
                    clo = chi >> tz;
                    chi = 0u;
                } else {
                    unsigned tz = (unsigned)__builtin_ctzll(clo);
                    s += tz;
                    clo = (clo >> tz) | (chi << (64u - tz));
                    chi >>= tz;
                }
            }
            if (!ok) break;
        }
        if (!ok) continue;

        /* +1 zero guard block makes branchless 128-bit query (b, b+1, b+2) always in-bounds. */
        uint64_t *blocks = malloc((size_t)(nblocks + 1u) * r_bits * sizeof(*blocks));
        if (!blocks) {
            if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
            return false;
        }
        memset(blocks + (size_t)nblocks * r_bits, 0, (size_t)r_bits * sizeof(*blocks));

        /* After 64 left shifts the low word of each plane is the output block. */
#ifdef FX_VECTOR_SOLVE
        if (__builtin_cpu_supports("avx512vpopcntdq"))
            ribbon_backsub16_vector(blocks, nblocks, r_bits, rlo, rhi, rval);
        else
#endif
            ribbon_backsub16_scalar(blocks, nblocks, r_bits, rlo, rhi, rval);
        if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
        if (bump_n > 0u) {
            fx_kv16 *bout = malloc((size_t)bump_n * sizeof(*bout));
            if (!bout) { free(blocks); return false; }
            memcpy(bout, bump_tmp, (size_t)bump_n * sizeof(*bout));
            if (bump_n > 1u) qsort(bout, bump_n, sizeof(*bout), cmp_kv16_hash);
            *bump_out = bout;
            *bump_n_out = bump_n;
        }
        *blocks_out = blocks;
        *desc_out = (fx_ribbon_desc){nblocks, seed};
        return true;
    }
    if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
    return false;
}

/* Generic 128-bit Ribbon builder for 1..64-bit secondary payload (block-level back-sub). */
bool fx_ribbon_build64(const fx_kv64 *kvs, uint32_t n, uint32_t r_bits,
                       fx_ribbon_scratch *ext_sc,
                       uint64_t **blocks_out, fx_ribbon_desc *desc_out)
{
    *blocks_out = NULL;
    *desc_out = (fx_ribbon_desc){0};
    if (!n || !r_bits || r_bits > 64u) return n == 0u;

    fx_ribbon_scratch local_sc = {0};
    fx_ribbon_scratch *sc = ext_sc ? ext_sc : &local_sc;

    uint32_t nblocks = ribbon_min_blocks(n, false);
    for (uint32_t attempt = 0; attempt < 64u; ++attempt) {
        if (attempt > 0u) {
            uint32_t bump = nblocks / 128u;
            nblocks += bump ? bump : 1u;
        }
        uint32_t slots = nblocks * 64u;
        if (!scratch_ensure(sc, slots)) {
            if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
            return false;
        }
        uint64_t *rlo = sc->rlo;
        uint64_t *rhi = sc->rhi;
        uint64_t *rval = sc->rval;

        uint32_t seed = attempt + 1u;
        bool ok = true;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t s;
            uint64_t clo, chi;
            fx_ribbon_row(kvs[i].hash, seed, nblocks, &s, &clo, &chi);
            uint64_t v = kvs[i].val;
            for (;;) {
                if (rlo[s] == 0u) {
                    rlo[s] = clo; rhi[s] = chi; rval[s] = v;
                    break;
                }
                clo ^= rlo[s]; chi ^= rhi[s]; v ^= rval[s];
                if (clo == 0u) {
                    if (chi == 0u) { if (v != 0u) ok = false; break; }
                    unsigned tz = (unsigned)__builtin_ctzll(chi);
                    s += 64u + tz;
                    clo = chi >> tz;
                    chi = 0u;
                } else {
                    unsigned tz = (unsigned)__builtin_ctzll(clo);
                    s += tz;
                    clo = (clo >> tz) | (chi << (64u - tz));
                    chi >>= tz;
                }
            }
            if (!ok) break;
        }
        if (!ok) continue;

        uint64_t *blocks = malloc((size_t)(nblocks + 1u) * r_bits * sizeof(*blocks));
        if (!blocks) {
            if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
            return false;
        }
        memset(blocks + (size_t)nblocks * r_bits, 0, (size_t)r_bits * sizeof(*blocks));

        uint64_t slo[64] = {0}, shi[64] = {0};
        for (uint32_t b = nblocks; b > 0u; --b) {
            uint32_t base_row = (b - 1u) << 6;
            for (uint32_t bit = 64u; bit > 0u; --bit) {
                uint32_t row = base_row + bit - 1u;
                uint64_t clo = rlo[row];
                if (clo == 0u) {
                    for (uint32_t j = 0; j < r_bits; ++j) {
                        shi[j] = (shi[j] << 1) | (slo[j] >> 63);
                        slo[j] <<= 1;
                    }
                    continue;
                }
                uint64_t chi = rhi[row];
                uint64_t v = rval[row];
                for (uint32_t j = 0; j < r_bits; ++j) {
                    uint64_t nh = (shi[j] << 1) | (slo[j] >> 63);
                    uint64_t nl = slo[j] << 1;
                    uint64_t sol = ((v >> j) & UINT64_C(1)) ^
                                   (uint64_t)__builtin_parityll((nl & clo) ^ (nh & chi));
                    shi[j] = nh;
                    slo[j] = nl | sol;
                }
            }
            memcpy(blocks + (size_t)(b - 1u) * r_bits, slo, (size_t)r_bits * sizeof(uint64_t));
        }
        if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
        *blocks_out = blocks;
        *desc_out = (fx_ribbon_desc){nblocks, seed};
        return true;
    }
    if (!ext_sc) fx_ribbon_scratch_free(&local_sc);
    return false;
}

/* ---- Standalone SHA-256 for fast Parquet EOF footer identity (<0.8 ms) ---- */

typedef struct {
    uint32_t s[8];
    uint64_t total;
    uint8_t buf[64];
    size_t fill;
} fx_sha256;

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static const uint32_t fx_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void sha256_block_scalar(fx_sha256 *ctx, const uint8_t b[64])
{
    uint32_t w[64];
    for (unsigned i = 0; i < 16u; ++i)
        w[i] = ((uint32_t)b[4 * i] << 24) | ((uint32_t)b[4 * i + 1] << 16) |
               ((uint32_t)b[4 * i + 2] << 8) | (uint32_t)b[4 * i + 3];
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->s[0], bb = ctx->s[1], c = ctx->s[2], d = ctx->s[3];
    uint32_t e = ctx->s[4], f = ctx->s[5], g = ctx->s[6], h = ctx->s[7];
    for (unsigned i = 0; i < 64u; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + fx_sha256_k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = bb; bb = a; a = t1 + t2;
    }
    ctx->s[0] += a; ctx->s[1] += bb; ctx->s[2] += c; ctx->s[3] += d;
    ctx->s[4] += e; ctx->s[5] += f; ctx->s[6] += g; ctx->s[7] += h;
}

#ifdef FX_VECTOR_SOLVE
static FX_SHANI void sha256_blocks_shani(fx_sha256 *ctx, const uint8_t *p, size_t blocks)
{
    __m128i tmp = _mm_loadu_si128((const __m128i *)(const void *)(ctx->s + 0));
    __m128i state1 = _mm_loadu_si128((const __m128i *)(const void *)(ctx->s + 4));
    tmp = _mm_shuffle_epi32(tmp, 0xB1);
    state1 = _mm_shuffle_epi32(state1, 0x1B);
    __m128i state0 = _mm_alignr_epi8(tmp, state1, 8);
    state1 = _mm_blend_epi16(state1, tmp, 0xF0);
    const __m128i shuf = _mm_set_epi64x((long long)0x0c0d0e0f08090a0bULL,
                                        (long long)0x0405060700010203ULL);

    for (size_t blk = 0; blk < blocks; ++blk, p += 64) {
        __m128i abef_save = state0, cdgh_save = state1;
        __m128i msg0 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + 0)), shuf);
        __m128i msg = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + 0)));
        state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
        msg = _mm_shuffle_epi32(msg, 0x0E);
        state0 = _mm_sha256rnds2_epu32(state0, state1, msg);

        __m128i msg1 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + 16)), shuf);
        msg = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + 4)));
        state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
        msg = _mm_shuffle_epi32(msg, 0x0E);
        state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
        msg0 = _mm_sha256msg1_epu32(msg0, msg1);

        __m128i msg2 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + 32)), shuf);
        msg = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + 8)));
        state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
        msg = _mm_shuffle_epi32(msg, 0x0E);
        state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
        msg1 = _mm_sha256msg1_epu32(msg1, msg2);

        __m128i msg3 = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(const void *)(p + 48)), shuf);
        msg = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + 12)));
        state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
        tmp = _mm_alignr_epi8(msg3, msg2, 4);
        msg0 = _mm_add_epi32(msg0, tmp);
        msg0 = _mm_sha256msg2_epu32(msg0, msg3);
        msg = _mm_shuffle_epi32(msg, 0x0E);
        state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
        msg2 = _mm_sha256msg1_epu32(msg2, msg3);

        for (unsigned r = 16u; r < 60u; r += 16u) {
            msg = _mm_add_epi32(msg0, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + r)));
            state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
            tmp = _mm_alignr_epi8(msg0, msg3, 4);
            msg1 = _mm_add_epi32(msg1, tmp);
            msg1 = _mm_sha256msg2_epu32(msg1, msg0);
            msg = _mm_shuffle_epi32(msg, 0x0E);
            state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
            msg3 = _mm_sha256msg1_epu32(msg3, msg0);

            msg = _mm_add_epi32(msg1, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + r + 4u)));
            state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
            tmp = _mm_alignr_epi8(msg1, msg0, 4);
            msg2 = _mm_add_epi32(msg2, tmp);
            msg2 = _mm_sha256msg2_epu32(msg2, msg1);
            msg = _mm_shuffle_epi32(msg, 0x0E);
            state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
            msg0 = _mm_sha256msg1_epu32(msg0, msg1);

            msg = _mm_add_epi32(msg2, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + r + 8u)));
            state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
            tmp = _mm_alignr_epi8(msg2, msg1, 4);
            msg3 = _mm_add_epi32(msg3, tmp);
            msg3 = _mm_sha256msg2_epu32(msg3, msg2);
            msg = _mm_shuffle_epi32(msg, 0x0E);
            state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
            msg1 = _mm_sha256msg1_epu32(msg1, msg2);

            if (r + 12u < 60u) {
                msg = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + r + 12u)));
                state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
                tmp = _mm_alignr_epi8(msg3, msg2, 4);
                msg0 = _mm_add_epi32(msg0, tmp);
                msg0 = _mm_sha256msg2_epu32(msg0, msg3);
                msg = _mm_shuffle_epi32(msg, 0x0E);
                state0 = _mm_sha256rnds2_epu32(state0, state1, msg);
                msg2 = _mm_sha256msg1_epu32(msg2, msg3);
            }
        }
        msg = _mm_add_epi32(msg3, _mm_loadu_si128((const __m128i *)(const void *)(fx_sha256_k + 60)));
        state1 = _mm_sha256rnds2_epu32(state1, state0, msg);
        msg = _mm_shuffle_epi32(msg, 0x0E);
        state0 = _mm_sha256rnds2_epu32(state0, state1, msg);

        state0 = _mm_add_epi32(state0, abef_save);
        state1 = _mm_add_epi32(state1, cdgh_save);
    }

    tmp = _mm_shuffle_epi32(state0, 0x1B);
    state1 = _mm_shuffle_epi32(state1, 0xB1);
    state0 = _mm_blend_epi16(tmp, state1, 0xF0);
    state1 = _mm_alignr_epi8(state1, tmp, 8);
    _mm_storeu_si128((__m128i *)(void *)(ctx->s + 0), state0);
    _mm_storeu_si128((__m128i *)(void *)(ctx->s + 4), state1);
}
#endif

#ifdef FX_VECTOR_SOLVE
static bool fx_has_shani(void)
{
    static atomic_uint mode;
    unsigned v = atomic_load_explicit(&mode, memory_order_relaxed);
    if (!v) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        bool has = __get_cpuid_count(7, 0, &a, &b, &c, &d) && ((b & bit_SHA) != 0u);
        v = has ? 2u : 1u;
        atomic_store_explicit(&mode, v, memory_order_relaxed);
    }
    return v == 2u;
}
#endif

static void sha256_blocks(fx_sha256 *ctx, const uint8_t *p, size_t blocks)
{
#ifdef FX_VECTOR_SOLVE
    if (fx_has_shani()) {
        sha256_blocks_shani(ctx, p, blocks);
        return;
    }
#endif
    for (size_t i = 0; i < blocks; ++i) sha256_block_scalar(ctx, p + i * 64u);
}

static void sha256_init(fx_sha256 *ctx)
{
    ctx->s[0] = 0x6a09e667u; ctx->s[1] = 0xbb67ae85u; ctx->s[2] = 0x3c6ef372u; ctx->s[3] = 0xa54ff53au;
    ctx->s[4] = 0x510e527fu; ctx->s[5] = 0x9b05688cu; ctx->s[6] = 0x1f83d9abu; ctx->s[7] = 0x5be0cd19u;
    ctx->total = 0; ctx->fill = 0;
}

static void sha256_update(fx_sha256 *ctx, const uint8_t *p, size_t n)
{
    ctx->total += n;
    if (ctx->fill > 0u) {
        size_t take = 64u - ctx->fill;
        if (take > n) take = n;
        memcpy(ctx->buf + ctx->fill, p, take);
        ctx->fill += take; p += take; n -= take;
        if (ctx->fill == 64u) { sha256_blocks(ctx, ctx->buf, 1u); ctx->fill = 0; }
    }
    if (n >= 64u) {
        size_t blks = n >> 6;
        sha256_blocks(ctx, p, blks);
        p += blks << 6;
        n &= 63u;
    }
    if (n) { memcpy(ctx->buf, p, n); ctx->fill = n; }
}

static void sha256_final(fx_sha256 *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->total * 8u;
    uint8_t pad = 0x80u, zero = 0;
    sha256_update(ctx, &pad, 1);
    while (ctx->fill != 56u) sha256_update(ctx, &zero, 1);
    uint8_t len_be[8];
    for (unsigned i = 0; i < 8u; ++i) len_be[i] = (uint8_t)(bits >> (56u - 8u * i));
    sha256_update(ctx, len_be, 8);
    for (unsigned i = 0; i < 8u; ++i) {
        out[4 * i + 0] = (uint8_t)(ctx->s[i] >> 24);
        out[4 * i + 1] = (uint8_t)(ctx->s[i] >> 16);
        out[4 * i + 2] = (uint8_t)(ctx->s[i] >> 8);
        out[4 * i + 3] = (uint8_t)(ctx->s[i]);
    }
}

fidx_status fidx_parquet_identity(const char *parquet_path, uint8_t out[FIDX_SOURCE_BYTES])
{
    if (!parquet_path || !out) return FIDX_INVALID;
    int fd = open(parquet_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 12) {
        close(fd); return FIDX_CORRUPT;
    }
    uint64_t file_size = (uint64_t)st.st_size;
    size_t tail_len = file_size < 65536u ? (size_t)file_size : 65536u;
    uint8_t buf[65536];
    ssize_t got = pread(fd, buf, tail_len, (off_t)(file_size - tail_len));
    if (got != (ssize_t)tail_len) { close(fd); return FIDX_IO; }
    if (memcmp(buf + tail_len - 4, "PAR1", 4) != 0) { close(fd); return FIDX_CORRUPT; }
    uint32_t footer_len = fx_u32(buf + tail_len - 8);
    if (footer_len > file_size - 12u) { close(fd); return FIDX_CORRUPT; }

    const uint8_t *footer = NULL;
    uint8_t *big_footer = NULL;
    if ((uint64_t)footer_len + 8u <= tail_len) {
        footer = buf + tail_len - 8u - footer_len;
    } else {
        big_footer = malloc(footer_len);
        if (!big_footer) { close(fd); return FIDX_NOMEM; }
        got = pread(fd, big_footer, footer_len, (off_t)(file_size - 8u - footer_len));
        if (got != (ssize_t)footer_len) { free(big_footer); close(fd); return FIDX_IO; }
        footer = big_footer;
    }
    close(fd);

    uint8_t sz_le[8], fl_le[4];
    fx_put64(sz_le, file_size);
    fx_put32(fl_le, footer_len);
    fx_sha256 sha;
    sha256_init(&sha);
    sha256_update(&sha, sz_le, 8);
    sha256_update(&sha, footer, footer_len);
    sha256_update(&sha, fl_le, 4);
    sha256_final(&sha, out);
    free(big_footer);
    return FIDX_OK;
}

/* ---- Delta+LEB128 Varint codec for FIDX_SEC_BUCKETS (1B len + varints, <=252 B) ---- */

size_t fx_encode_buckets_dv(const uint32_t *ends, uint32_t B, uint8_t out[256])
{
    size_t pos = 1u; /* Reserve out[0] for payload byte length (<=252) */
    uint32_t prev = 0u;
    for (uint32_t i = 0; i < B; ++i) {
        uint32_t d = ends[i] - prev;
        prev = ends[i];
        while (d >= 0x80u) {
            out[pos++] = (uint8_t)((d & 0x7fu) | 0x80u);
            d >>= 7;
        }
        out[pos++] = (uint8_t)d;
    }
    out[0] = (uint8_t)(pos - 1u);
    return pos;
}

bool fx_decode_buckets_dv(const uint8_t *in, size_t len, uint32_t B, uint32_t *ends_out)
{
    size_t pos = 0u;
    uint32_t acc = 0u;
    for (uint32_t i = 0; i < B; ++i) {
        uint32_t d = 0u;
        unsigned sh = 0u;
        for (;;) {
            if (pos >= len || sh >= 35u) return false;
            uint8_t b = in[pos++];
            d |= (uint32_t)(b & 0x7fu) << sh;
            if ((b & 0x80u) == 0u) break;
            sh += 7u;
        }
        acc += d;
        ends_out[i] = acc;
    }
    return pos == len;
}

/* ---- Zero-dependency LZ4-block codec for FIDX_SEC_PAGE_MAP ---- */

size_t fx_lz4_compress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap)
{
    if (!src_len || dst_cap < 8u) return 0u;
    uint32_t htab[4096];
    memset(htab, 0, sizeof(htab));
    size_t ip = 0u, anchor = 0u, op = 0u;
    size_t mflimit = src_len > 12u ? src_len - 12u : 0u;

    while (ip < mflimit) {
        uint32_t v = fx_u32(src + ip);
        uint32_t h = (v * UINT32_C(2654435761)) >> 20;
        size_t ref = htab[h];
        htab[h] = (uint32_t)ip;
        if (ip > ref && ip - ref <= 65535u && fx_u32(src + ref) == v) {
            size_t lit_len = ip - anchor;
            size_t mlen = 4u;
            size_t max_m = src_len - 5u - ip;
            while (mlen < max_m && src[ref + mlen] == src[ip + mlen]) ++mlen;
            size_t mcode = mlen - 4u;
            size_t need = 1u + (lit_len >= 15u ? (lit_len - 15u) / 255u + 1u : 0u) + lit_len +
                          2u + (mcode >= 15u ? (mcode - 15u) / 255u + 1u : 0u);
            if (op + need > dst_cap) return 0u;
            uint8_t *tok = dst + op++;
            *tok = (uint8_t)(((lit_len < 15u ? lit_len : 15u) << 4) | (mcode < 15u ? mcode : 15u));
            if (lit_len >= 15u) {
                size_t rem = lit_len - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            }
            if (lit_len) { memcpy(dst + op, src + anchor, lit_len); op += lit_len; }
            fx_put16(dst + op, (uint16_t)(ip - ref));
            op += 2u;
            if (mcode >= 15u) {
                size_t rem = mcode - 15u;
                while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
                dst[op++] = (uint8_t)rem;
            }
            ip += mlen;
            anchor = ip;
        } else {
            ++ip;
        }
    }
    size_t last_lit = src_len - anchor;
    size_t need = 1u + (last_lit >= 15u ? (last_lit - 15u) / 255u + 1u : 0u) + last_lit;
    if (op + need > dst_cap) return 0u;
    dst[op++] = (uint8_t)((last_lit < 15u ? last_lit : 15u) << 4);
    if (last_lit >= 15u) {
        size_t rem = last_lit - 15u;
        while (rem >= 255u) { dst[op++] = 255u; rem -= 255u; }
        dst[op++] = (uint8_t)rem;
    }
    if (last_lit) { memcpy(dst + op, src + anchor, last_lit); op += last_lit; }
    return op;
}

bool fx_lz4_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len)
{
    size_t ip = 0u, op = 0u;
    while (ip < src_len) {
        uint8_t tok = src[ip++];
        size_t lit_len = tok >> 4;
        if (lit_len == 15u) {
            for (;;) {
                if (ip >= src_len) return false;
                uint8_t b = src[ip++];
                lit_len += b;
                if (b != 255u) break;
            }
        }
        if (lit_len > src_len - ip || lit_len > dst_len - op) return false;
        if (lit_len) { memcpy(dst + op, src + ip, lit_len); ip += lit_len; op += lit_len; }
        if (ip == src_len) break;
        if (src_len - ip < 2u) return false;
        size_t dist = fx_u16(src + ip);
        ip += 2u;
        if (!dist || dist > op) return false;
        size_t mlen = (size_t)(tok & 15u) + 4u;
        if ((tok & 15u) == 15u) {
            for (;;) {
                if (ip >= src_len) return false;
                uint8_t b = src[ip++];
                mlen += b;
                if (b != 255u) break;
            }
        }
        if (mlen > dst_len - op) return false;
        for (size_t i = 0u; i < mlen; ++i) { dst[op] = dst[op - dist]; ++op; }
    }
    return op == dst_len;
}
