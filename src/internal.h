#ifndef FIDX_INTERNAL_H
#define FIDX_INTERNAL_H

#include "fidx.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    FX_HEADER_BYTES   = 64,
    FX_SEC_ENTRY      = 24,
    FX_COL_PREFIX     = 24, /* u64 seed, u16 name_len, u16 pipe_len, u32 flags, u64 reserved/pad */
    FX_GROUP_DESC     = 12, /* u32 buckets, u32 filter_blocks, u32 posting_bytes */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_FILTER_BYTES   = 32,
    FX_BUCKET_BYTES   = 96,
    FX_BUCKET_SLOTS   = 16,
    FX_MIN_BUCKETS    = 4,
    FX_FRAME_HEADER   = 16,
    FX_FRAME_ROWS     = 128
};

#define FX_REF_INLINE UINT32_C(0x80000000)
#define FX_REF_OMIT   UINT32_C(0x7fffffff)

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
    uint32_t buckets;
    uint32_t filters;
    uint32_t posting_bytes;
} fx_group_layout;

typedef struct {
    uint32_t remaining;
    uint32_t last_row;
    uint32_t prev_row;
    uint32_t next_ref; /* 0 if final frame; else 1-based byte offset into group postings */
} fx_frame_hdr;

/* Little-endian unaligned helpers (single instruction on x86_64). */
static inline uint16_t fx_u16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint32_t fx_u32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t fx_u64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void fx_put16(uint8_t *p, uint16_t v) { memcpy(p, &v, sizeof(v)); }
static inline void fx_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof(v)); }
static inline void fx_put64(uint8_t *p, uint64_t v) { memcpy(p, &v, sizeof(v)); }

static inline uint32_t fx_ceil(uint32_t n, uint32_t d) { return n / d + (n % d != 0); }

static inline bool fx_omit(uint32_t count, uint32_t rows)
{
    return (uint64_t)count * 100u > (uint64_t)rows * 3u;
}

/* Buffer helpers (in codec.c). */
bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

/* Hashing & pipeline (key.c + xxh3.c). */
bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

/* CRC32C & x86_64 SIMD detection (crc32c.c). */
uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);
bool fx_has_avx2(void);

/* Codec primitives (codec.c). */
static inline uint32_t fx_filter_index(uint64_t hash, uint32_t blocks)
{
    return (uint32_t)(((hash >> 32) * (uint64_t)blocks) >> 32);
}

static inline uint32_t fx_bucket_index(uint64_t hash, uint32_t buckets)
{
    return (uint32_t)hash & (buckets - 1u);
}

static inline uint16_t fx_fingerprint(uint64_t hash)
{
    return (uint16_t)(hash >> 48);
}

uint32_t fx_bucket_count_for(uint32_t distinct);
uint32_t fx_filter_count_for(uint32_t distinct);
void fx_filter_add(uint8_t *block32, uint64_t hash);
bool fx_filter_test(const uint8_t *block32, uint64_t hash);
unsigned fx_bucket_match_mask(const uint8_t *bucket96, uint16_t fp);

bool fx_encode_postings(fx_buf *out, const uint32_t *rows, uint32_t count, uint32_t *ref_out);
bool fx_decode_frame(const uint8_t *postings, size_t post_len, uint32_t ref,
                     uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *out_rows,
                     uint32_t *out_count);
bool fx_read_frame_hdr(const uint8_t *postings, size_t post_len, uint32_t ref,
                       uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *frame_count);

#endif
