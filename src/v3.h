#ifndef FIDX_V3_H
#define FIDX_V3_H

#include "internal.h"

enum {
    FX3_ALIGN = 64, FX3_ENTRY = 16, FX3_FILTER = 64, FX3_BUCKET = 128,
    FX3_SLOTS = 16, FX3_PAGE = 4096, FX3_FRAME = 16, FX3_BLOCK = 128,
    FX3_MIN_BUCKETS = 4,
    FX4_FILTER = 32, FX4_BUCKET = 96, FX4_FILTERS = 127, FX4_BUCKETS = 42
};
#define FX3_INLINE UINT32_C(0x80000000)

typedef struct { uint64_t hash; uint32_t row; } fx3_pair;
typedef struct { uint32_t buckets, pages, filters; } fx3_layout;

static inline bool fx_tiered(uint8_t version)
{
    return version == FX_V3 || version == FX_V4 || version == FX_V5 || version == FX_V6;
}

static inline bool fx_compact(uint8_t version)
{
    return version == FX_V4 || version == FX_V5 || version == FX_V6;
}

typedef enum { FX_FILTER, FX_DIRECTORY } fx_tier;

typedef struct {
    size_t offset, size, record;
    uint32_t index;
} fx_unit;

size_t fx_tier_size(uint8_t version, fx_tier tier, uint32_t count);
fx_unit fx_tier_unit(uint8_t version, fx_tier tier, uint32_t count, uint32_t record);
size_t fx_tier_size_ex(uint8_t version, uint16_t flags, fx_tier tier, uint32_t count);
fx_unit fx_tier_unit_ex(uint8_t version, uint16_t flags, fx_tier tier, uint32_t count, uint32_t record);
uint32_t fx_tier_crc(uint8_t version, fx_tier tier, uint32_t identity, uint32_t group,
                     uint32_t index, const uint8_t *p, size_t unit);
size_t fx3_header_size(uint32_t groups, size_t column, size_t pipe);
bool fx3_valid_layout(fx3_layout layout, uint32_t rows, uint8_t version);
uint32_t fx3_filter_index(uint64_t hash, uint32_t blocks);
uint32_t fx3_bucket_index(uint64_t hash, uint32_t buckets);
uint16_t fx3_fingerprint(uint64_t hash);
bool fx3_filter_test(const uint8_t *p, uint64_t hash);
unsigned fx3_matches(const uint8_t *p, uint16_t fp);
uint32_t fx3_unit_crc(uint32_t identity, uint32_t group, uint32_t index,
                      const uint8_t *p, size_t unit);

/* Sorted by (hash,row). A hash collision combines rows, never drops them. */
bool fx3_encode(const fx3_pair *pairs, uint32_t count, uint32_t identity, uint32_t group,
                uint8_t version, uint16_t flags,
                fx_buf *directory, fx_buf *pages, fx_buf *filters,
                fx3_layout *layout, fidx_group_stats *stats);
/* Input rows are in ascending order. Equal hashes retain that order. */
void fx3_sort_pairs(fx3_pair *pairs, fx3_pair *scratch, uint32_t count);

typedef struct {
    uint32_t remaining, last, base, next;
    const uint8_t *data, *end;
} fx3_frame;

bool fx3_parse_frame(const uint8_t page[FX3_PAGE], uint32_t offset,
                     uint32_t rows, uint32_t ref, fx3_frame *frame);
bool fx3_decode_frame(fx3_frame frame, uint32_t rows, uint32_t ids[FX3_BLOCK]);

#endif
