#ifndef FIDX_INTERNAL_H
#define FIDX_INTERNAL_H

#include "fidx.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    FX_HEADER_BYTES   = 64,
    FX_SEC_ENTRY      = 24,
    FX_COL_PREFIX     = 24,
    FX_GROUP_DESC     = 16, /* ribbon1(nblocks, (blk_bits<<24)|seed) + ribbon2(nblocks, seed) */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_SMASH          = 32u,
    FX_STRIPES        = 256u,
    FX_TINY_BLOCKS    = 256u,  /* RGs <256 blocks stay in Tier 1a; >=256 blocks use 256-stripe FP/BLK Tier 2 */
    FX_STRIPE_MIN     = 262144u /* Columns <=256 KiB stay contiguous (0 stripe math!) */
};

#define FX_FLAG_HAS_BUMP    UINT32_C(0x00800000)
#define FX_FLAG_EXACT_PAGES UINT32_C(0x00400000)
#define FX_SEED_MASK        UINT32_C(0x003fffff)

#define FX_COL_FLAG_GLOBAL  UINT32_C(0x00000001)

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
    fx_ribbon_desc r1; /* Primary (fp_bits + blk_bits)-bit 128-bit Ribbon */
    fx_ribbon_desc r2; /* Secondary (1u << blk_bits)-bit 128-bit Ribbon (0 if blk_bits == 0) */
    uint8_t blk_bits;  /* 0 (RG filter only) or 2..6 (B = (1<<blk_bits)-1 exact buckets) */
    bool exact_pages;  /* True if Delta+Varint bucket_ends[] stored in FIDX_SEC_BUCKETS */
    bool has_bump;     /* True if BuRR bumped keys stored in FIDX_SEC_BUMP */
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
 * - Hot keys route through RIBBON2 (zero hot_tag FP amplification!), so
 *   blk_bits 0, 2..3, 5..6 all use fp9 (0.195% FPR); blk_bits 4 uses fp8 (0.391%). */
static inline uint32_t fx_fp_bits(uint8_t blk_bits)
{
    return (blk_bits == 4u) ? 8u : 9u;
}
static inline uint32_t fx_r1_bits(uint8_t blk_bits) { return fx_fp_bits(blk_bits) + blk_bits; }
static inline uint32_t fx_r2_bits(uint8_t blk_bits) { return blk_bits ? (1u << blk_bits) : 0u; }
static inline uint32_t fx_num_buckets(uint8_t blk_bits) { return blk_bits ? ((1u << blk_bits) - 1u) : 0u; }

/* +1 guard block so branchless query can always read b0 and b1 without bounds branches. */
static inline size_t fx_ribbon_bytes(uint32_t nblocks, uint32_t r_bits)
{
    return (nblocks && r_bits) ? (size_t)(nblocks + 1u) * (size_t)r_bits * 8u : 0u;
}

static inline uint16_t fx_fp(uint64_t hash, uint32_t fp_bits)
{
    return (uint16_t)(hash >> (64u - fp_bits));
}

static inline uint64_t fx_fp1(uint64_t hash)
{
    return (hash >> 54) & UINT64_C(1);
}

/* Map coarse bucket b in [0, B) to exact canonical 63-bit mask (zero false negatives). */
static inline uint64_t fx_bucket_to_mask63(uint32_t b, uint32_t B)
{
    uint32_t s = (b * FIDX_BLOCKS + B - 1u) / B;
    uint32_t e = ((b + 1u) * FIDX_BLOCKS + B - 1u) / B;
    return ((UINT64_C(1) << (e - s)) - UINT64_C(1)) << s;
}

/* Seed-invariant Smash-32 start position: EVERY RG (regardless of seed or nblocks!) maps
 * the same key to the exact same proportional stripe k in [0..255] -> 0 seed>1 seeks EVER! */
static inline uint32_t fx_ribbon_start(uint64_t pos_mix, uint32_t nblocks)
{
    uint32_t num_starts = nblocks * 64u - 127u;
    uint32_t range = num_starts + 2u * FX_SMASH;
    __extension__ uint32_t raw =
        (uint32_t)((((unsigned __int128)pos_mix) * (uint64_t)range) >> 64);
    return raw < FX_SMASH ? 0u
                          : (raw >= FX_SMASH + num_starts ? num_starts - 1u : raw - FX_SMASH);
}

/* Smash-32 128-bit Ribbon row-start (seed-invariant) & 128-bit GF(2) coefficients (seed-dependent). */
static inline void fx_ribbon_row(uint64_t hash, uint32_t seed, uint32_t nblocks,
                                 uint32_t *start_out, uint64_t *clo_out, uint64_t *chi_out)
{
    *start_out = fx_ribbon_start(fx_mix64(hash), nblocks);
    uint64_t coef = fx_mix64(hash ^ ((uint64_t)seed * UINT64_C(0x9e3779b97f4a7c15)));
    *clo_out = fx_mix64(coef ^ UINT64_C(0xa0761d6478bd642f)) | UINT64_C(1);
    *chi_out = fx_mix64(coef ^ UINT64_C(0xe7037ed1a0b428db));
}

bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);

/* O(1) Power-of-2 Buddy Allocator (in arena.c): zero hot-path glibc malloc/free. */
void *fx_buddy_alloc(size_t size);
void *fx_buddy_realloc(void *ptr, size_t copy_bytes, size_t new_size);
void fx_buddy_free(void *ptr);

static inline void fx_buf_free(fx_buf *b)
{
    if (b && b->p) fx_buddy_free(b->p);
    if (b) *b = (fx_buf){0};
}

typedef struct {
    uint64_t *rlo;
    uint64_t *rhi;
    uint64_t *rval;
    size_t slots_cap;
} fx_ribbon_scratch;

static inline void fx_ribbon_scratch_free(fx_ribbon_scratch *sc)
{
    if (!sc) return;
    fx_buddy_free(sc->rlo); /* Single contiguous buddy block holds rlo | rhi | rval */
    *sc = (fx_ribbon_scratch){0};
}

/* Proportional stripe partitioning (256 stripes, exact O(1) bijection for any total_blks >= 1). */
static inline uint32_t fx_stripe_start(uint32_t total_blks, uint32_t k)
{
    return (uint32_t)(((uint64_t)k * (uint64_t)total_blks) >> 8);
}

static inline uint32_t fx_block_stripe(uint32_t total_blks, uint32_t b)
{
    return (uint32_t)((((uint64_t)(b + 1u) << 8) - UINT64_C(1)) / (uint64_t)total_blks);
}

/* Generic bit-sliced 128-bit Ribbon builders + BuRR + compression codecs (in codec.c).
 * When dst_buf != NULL, solved blocks are written directly into dst_buf (zero temp alloc/memcpy!).
 * When dst_buf == NULL, solved blocks are returned in *blocks_out (allocated via fx_buddy_alloc). */
bool fx_ribbon_build16(const fx_kv16 *kvs, uint32_t n, uint32_t r_bits,
                       fx_ribbon_scratch *sc, fx_buf *dst_buf,
                       uint64_t **blocks_out, fx_ribbon_desc *desc_out,
                       fx_kv16 **bump_out, uint32_t *bump_n_out);
bool fx_ribbon_build64(const fx_kv64 *kvs, uint32_t n, uint32_t r_bits,
                       fx_ribbon_scratch *sc, fx_buf *dst_buf,
                       uint64_t **blocks_out, fx_ribbon_desc *desc_out);

size_t fx_encode_buckets_dv(const uint32_t *ends, uint32_t B, uint8_t out[256]);
bool fx_decode_buckets_dv(const uint8_t *in, size_t len, uint32_t B, uint32_t *ends_out);

#endif
