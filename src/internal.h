#ifndef FIDX_INTERNAL_H
#define FIDX_INTERNAL_H

#include "fidx.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    FX_HEADER_BYTES   = 64,
    FX_SEC_ENTRY      = 24,
    FX_COL_PREFIX     = 24,
    FX_GROUP_DESC     = 16, /* ribbon1(nblocks, (blk_bits<<24)|seed) + ribbon2(nblocks, seed) */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_SMASH          = 16u
};

#define FX_FLAG_INTERLEAVED UINT32_C(0x00800000)
#define FX_FLAG_EXACT_PAGES UINT32_C(0x00400000)
#define FX_SEED_MASK        UINT32_C(0x003fffff)

#define FX_ALL_BLOCKS FIDX_ALL_BLOCKS

typedef struct {
    bool sliced;
    int32_t offset;
    uint32_t length;
} fx_pipeline;

typedef struct {
    uint8_t *p;
    size_t n;
    size_t cap;
} fx_buf;

typedef struct {
    uint32_t nblocks;  /* Number of 64-row bit-sliced Ribbon blocks (0 => empty) */
    uint32_t seed;     /* Hash seed (1..64) */
} fx_ribbon_desc;

typedef struct {
    fx_ribbon_desc r1; /* Primary (fp_bits + blk_bits)-bit 64-row Ribbon */
    fx_ribbon_desc r2; /* Secondary (1u << blk_bits)-bit 64-row Ribbon (0 if blk_bits == 0) */
    uint8_t blk_bits;  /* 0 (RG filter only) or 2..6 (B = (1<<blk_bits)-2 exact buckets) */
    bool exact_pages;  /* True if bucket_ends[] stored in FIDX_SEC_BUCKETS */
} fx_group_layout;

typedef struct {
    uint64_t hash;
    uint16_t val;
} fx_kv16;

typedef struct {
    uint64_t hash;
    uint64_t val;
} fx_kv64;

static inline uint16_t fx_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t fx_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t fx_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void fx_put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void fx_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void fx_put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static inline uint64_t fx_mix64(uint64_t x)
{
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

/* Cost-weighted fingerprint width:
 * - blk_bits == 0 (membership-only, tiny ~100 KB cols): fp9 (0.195% FPR)
 * - blk_bits 2..3 (coarse 2..6 buckets, 1 FP = 50k..300k rows): fp10 (0.098% FPR)
 * - blk_bits == 4 (14 buckets, ~20k rows/bucket): fp8 (0.391% FPR)
 * - blk_bits >= 5 (30..62 exact pages, 4k rows/page): fp9 (0.195% FPR) */
static inline uint32_t fx_fp_bits(uint8_t blk_bits)
{
    if (blk_bits == 0u) return 9u;
    if (blk_bits <= 3u) return 10u;
    if (blk_bits == 4u) return 8u;
    return 9u;
}
static inline uint32_t fx_r1_bits(uint8_t blk_bits) { return fx_fp_bits(blk_bits) + blk_bits; }
static inline uint32_t fx_r2_bits(uint8_t blk_bits) { return blk_bits ? (1u << blk_bits) : 0u; }
static inline uint32_t fx_num_buckets(uint8_t blk_bits) { return blk_bits ? ((1u << blk_bits) - 2u) : 0u; }

/* +1 guard block so branchless query can always read b0 and b1 without bounds branches. */
static inline size_t fx_ribbon_bytes(uint32_t nblocks, uint32_t r_bits)
{
    return (nblocks && r_bits) ? (size_t)(nblocks + 1u) * (size_t)r_bits * 8u : 0u;
}

static inline uint16_t fx_fp(uint64_t hash, uint32_t fp_bits)
{
    return (uint16_t)(hash >> (64u - fp_bits));
}

static inline uint64_t fx_fp2(uint64_t hash)
{
    return (hash >> 53) & UINT64_C(0x3);
}

/* Map coarse bucket b in [0, B) to exact canonical 62-bit mask (zero false negatives). */
static inline uint64_t fx_bucket_to_mask62(uint32_t b, uint32_t B)
{
    uint32_t s = (b * FIDX_BLOCKS + B - 1u) / B;
    uint32_t e = ((b + 1u) * FIDX_BLOCKS + B - 1u) / B;
    return ((UINT64_C(1) << (e - s)) - UINT64_C(1)) << s;
}

/* Smash-16 64-bit Ribbon row-start & 64-bit coefficient vector (bit 0 forced to 1). */
static inline void fx_ribbon_row(uint64_t hash, uint32_t seed, uint32_t nblocks,
                                 uint32_t *start_out, uint64_t *coeff_out)
{
    uint64_t x = fx_mix64(hash ^ ((uint64_t)seed * UINT64_C(0x9e3779b97f4a7c15)));
    uint32_t num_starts = nblocks * 64u - 63u;
    uint32_t range = num_starts + 2u * FX_SMASH;
    __extension__ uint32_t raw =
        (uint32_t)((((unsigned __int128)x) * (uint64_t)range) >> 64);
    uint32_t s = raw < FX_SMASH ? 0u
                                : (raw >= FX_SMASH + num_starts ? num_starts - 1u : raw - FX_SMASH);
    *start_out = s;
    *coeff_out = fx_mix64(x ^ UINT64_C(0xa0761d6478bd642f)) | UINT64_C(1);
}

bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);

/* Generic bit-sliced 64-bit Ribbon builders (in codec.c). */
bool fx_ribbon_build16(const fx_kv16 *kvs, uint32_t n, uint32_t r_bits,
                       uint32_t hint_nblocks, uint64_t **blocks_out, fx_ribbon_desc *desc_out);
bool fx_ribbon_build64(const fx_kv64 *kvs, uint32_t n, uint32_t r_bits,
                       uint64_t **blocks_out, fx_ribbon_desc *desc_out);

#endif
