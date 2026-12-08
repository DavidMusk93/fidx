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
    FX_GROUP_DESC     = 16, /* u32 seg_len, u32 seg_count, u32 overflow_cnt, u32 fuse_seed */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_OVERFLOW_ENTRY = 16, /* u64 hash, u64 block_mask */
    FX_OVERFLOW_TAG   = 63u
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
    uint32_t seg_len;      /* Power-of-2 segment length (0 = empty/skipped group) */
    uint32_t seg_count;    /* >= 3; fuse slots = seg_len * seg_count */
    uint32_t overflow_cnt; /* Sorted (u64 hash, u64 mask) entries for multi-block keys */
    uint32_t fuse_seed;    /* Peeling seed */
} fx_group_layout;

typedef struct {
    uint64_t hash;
    uint64_t mask; /* 63-bit block mask */
} fx_kv;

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

static inline uint16_t fx_fp10(uint64_t hash)
{
    return (uint16_t)((hash >> 54) & 0x3ffu);
}

/* 3-wise Binary Fuse addressing (3 distinct segments => h0 != h1 != h2 always). */
static inline void fx_fuse_locs(uint64_t hash, uint32_t fuse_seed,
                                uint32_t seg_len, uint32_t seg_count,
                                uint32_t *h0, uint32_t *h1, uint32_t *h2)
{
    uint64_t x = fx_mix64(hash ^ ((uint64_t)fuse_seed * UINT64_C(0x9e3779b97f4a7c15)));
    uint32_t mask = seg_len - 1u;
    __extension__ uint32_t seg =
        (uint32_t)((((unsigned __int128)x) * (uint64_t)(seg_count - 2u)) >> 64);
    *h0 = seg * seg_len + ((uint32_t)x & mask);
    *h1 = (seg + 1u) * seg_len + ((uint32_t)(x >> 16) & mask);
    *h2 = (seg + 2u) * seg_len + ((uint32_t)(x >> 32) & mask);
}

bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);

/* Binary Fuse 3-wise builder (in fuse.c). */
bool fx_fuse_build(const fx_kv *kvs, uint32_t n, uint16_t **table_out,
                   uint32_t *seg_len_out, uint32_t *seg_count_out, uint32_t *seed_out);

#endif
