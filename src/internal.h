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
    FX_GROUP_DESC     = 12, /* u32 buckets, u32 flags, u32 posting_bytes */
    FX_CRC_BYTES      = 4,
    FX_COLUMN_MAX     = 4096,
    FX_PIPE_MAX       = 64,
    FX_TAG_BLOCK      = 32, /* 16 * u16 fingerprints (0 = EMPTY sentinel) */
    FX_REF32_BLOCK    = 64, /* 16 * u32 refs */
    FX_REF16_BLOCK    = 32, /* 16 * u16 inline row IDs (when rows <= 65536 && all K==1) */
    FX_BUCKET_SLOTS   = 16,
    FX_MIN_BUCKETS    = 4,
    FX_FRAME_ROWS     = 128,
    FX_GFLAG_REF16    = 1u  /* Group uses 16-bit inline-only REFS (half size!) */
};

/* REF32 bit layout:
 *  - 0x00000000:                     empty slot
 *  - bit 31 == 1 (0x80000000 | row): inline K == 1 row ID (0 posting bytes)
 *  - bit 30 == 1 (0x40000000 | cnt): omitted slot (>3% of group_rows), exact row_count only!
 *  - bits 31..30 == 0 (1..0x3fffffff): 1-based byte offset into group POSTINGS */
#define FX_REF_INLINE      UINT32_C(0x80000000)
#define FX_REF_OMIT_FLAG   UINT32_C(0x40000000)
#define FX_REF_PAYLOAD     UINT32_C(0x3fffffff)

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
    uint32_t flags;         /* bit 0 = FX_GFLAG_REF16 */
    uint32_t posting_bytes;
} fx_group_layout;

typedef struct {
    uint32_t remaining;
    uint32_t last_row;
    uint32_t prev_row;
    uint32_t next_ref; /* 0 if final frame; else 1-based byte offset into group postings */
    bool is_short;     /* true = 1-byte header short StreamVByte (2..127 rows) */
} fx_frame_hdr;

static inline uint16_t fx_u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline uint32_t fx_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t fx_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline void fx_put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline void fx_put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void fx_put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline uint32_t fx_ceil(uint32_t n, uint32_t d) { return n / d + (n % d != 0); }

static inline bool fx_omit(uint32_t count, uint32_t rows)
{
    return (uint64_t)count * 100u > (uint64_t)rows * 3u;
}

static inline uint32_t fx_bucket_index(uint64_t hash, uint32_t buckets)
{
    return (uint32_t)hash & (buckets - 1u);
}

/* 16-bit non-zero fingerprint: 0 is reserved as EMPTY sentinel so misses
 * terminate inside the single 32-byte TAGS cache line without touching REFS! */
static inline uint16_t fx_fingerprint(uint64_t hash)
{
    uint16_t fp = (uint16_t)(hash >> 48);
    return fp ? fp : 1u;
}

bool fx_buf_grow(fx_buf *b, size_t extra);
bool fx_buf_append(fx_buf *b, const void *src, size_t n);

bool fx_parse_pipeline(const char *text, fx_pipeline *out);
bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size);
uint64_t fx_xxh3(const void *data, size_t len, uint64_t seed);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed);

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);
bool fx_has_avx2(void);

uint32_t fx_bucket_count_for(uint32_t distinct);
unsigned fx_tag_match_mask(const uint8_t *tag_block32, uint16_t fp);

bool fx_encode_postings(fx_buf *out, const uint32_t *rows, uint32_t count, uint32_t *ref_out);
bool fx_read_frame_hdr(const uint8_t *postings, size_t post_len, uint32_t ref,
                       uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *frame_count);
bool fx_decode_frame(const uint8_t *postings, size_t post_len, uint32_t ref,
                     uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *out_rows,
                     uint32_t *out_count);

#endif
