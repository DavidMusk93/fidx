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
    FX_GROUP_DESC     = 24, /* fuse1(seg_len, seg_count, seed) + fuse2(seg_len, seg_count, seed) */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_HOT_TAG        = 30u,
    FX_MULTI_TAG      = 31u
};

#define FX_ALL_BLOCKS ((UINT64_C(1) << FIDX_BLOCKS) - UINT64_C(1))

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
    uint32_t seg_len;
    uint32_t seg_count;
    uint32_t fuse_seed;
} fx_fuse_desc;

typedef struct {
    fx_fuse_desc f1; /* Primary 4-wise 14-bit Binary Fuse: (fp9 << 5) | blk5 */
    fx_fuse_desc f2; /* Secondary 4-wise u32 Binary Fuse: (fp2 << 30) | exact 30-bit block mask */
} fx_group_layout;

typedef struct {
    uint64_t hash;
    uint16_t val;
} fx_kv16;

typedef struct {
    uint64_t hash;
    uint32_t val;
} fx_kv32;

static inline uint16_t fx_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t fx_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t fx_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void fx_put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void fx_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void fx_put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static inline uint32_t fx_row_block(uint32_t row, uint32_t group_rows)
{
    return (uint32_t)(((uint64_t)row * FIDX_BLOCKS) / group_rows);
}

static inline uint64_t fx_mix64(uint64_t x)
{
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static inline size_t fx_fuse1_bytes(uint64_t cap)
{
    return cap ? (size_t)((cap * 14u + 7u) / 8u + 2u) : 0u;
}

static inline size_t fx_fuse2_bytes(uint64_t cap)
{
    return (size_t)(cap * 4u);
}

static inline uint16_t fx_get14(const uint8_t *tbl, uint32_t idx)
{
    size_t bit = (size_t)idx * 14u;
    return (uint16_t)((fx_u32(tbl + (bit >> 3)) >> (bit & 7u)) & 0x3fffu);
}

static inline uint16_t fx_fp9(uint64_t hash)
{
    return (uint16_t)((hash >> 55) & 0x1ffu);
}

static inline uint32_t fx_fp2(uint64_t hash)
{
    return (uint32_t)((hash >> 53) & 0x3u);
}

/* 4-wise Binary Fuse addressing (4 distinct segments => h0 != h1 != h2 != h3 always). */
static inline void fx_fuse4_locs(uint64_t hash, uint32_t fuse_seed,
                                 uint32_t seg_len, uint32_t seg_count,
                                 uint32_t *h0, uint32_t *h1, uint32_t *h2, uint32_t *h3)
{
    uint64_t x = fx_mix64(hash ^ ((uint64_t)fuse_seed * UINT64_C(0x9e3779b97f4a7c15)));
    uint32_t mask = seg_len - 1u;
    __extension__ uint32_t seg =
        (uint32_t)((((unsigned __int128)x) * (uint64_t)(seg_count - 3u)) >> 64);
    uint64_t y = fx_mix64(x ^ UINT64_C(0xa0761d6478bd642f));
    *h0 = seg * seg_len + ((uint32_t)x & mask);
    *h1 = (seg + 1u) * seg_len + ((uint32_t)(x >> 32) & mask);
    *h2 = (seg + 2u) * seg_len + ((uint32_t)y & mask);
    *h3 = (seg + 3u) * seg_len + ((uint32_t)(y >> 32) & mask);
}

bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);

/* 4-wise Binary Fuse Map builders (in codec.c). */
bool fx_fuse_build14(const fx_kv16 *kvs, uint32_t n, uint8_t **packed_out, fx_fuse_desc *desc_out);
bool fx_fuse_build32(const fx_kv32 *kvs, uint32_t n, uint32_t **table_out, fx_fuse_desc *desc_out);

#endif
