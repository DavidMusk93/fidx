#ifndef FIDX_INTERNAL_H
#define FIDX_INTERNAL_H

#include "fidx.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    FX_V1 = 1, FX_V2 = 2, FX_V3 = 3, FX_V4 = 4, FX_V5 = 5, FX_V6 = 6,
    FX_REP_RAW = 1, FX_REP_TAGGED = 2, FX_REP_TIERED = 3,
    FX_HEADER = 72, FX_GROUP_HEADER = 16, FX_CRC = 4,
    FX_RANK = 512, FX_STRIDE = 32, FX_COLUMN_MAX = 4096, FX_PIPE_MAX = 64
};

/* FIDX v7 and legacy FIDB v5 share source and row metadata. */
enum { FX_BLOCK_PREFIX = 48, FX_BLOCK_ENTRY = 20, FX_BLOCK_COLUMNS = 1024,
       FX_BLOCK_HEADER_MAX = 8 * 1024 * 1024, FX_BLOCK_CHECKSUM = 3,
       FX_BLOCK_PAGE_MAP = 4, FX_BLOCK_MAP_PREFIX = 64,
       FX_BLOCK_SHARED = 5, FX_BLOCK_FIDX = 7, FX_SHARED_PREFIX = 80, FX_SHARED_COLUMN = 32,
       FX_SHARED_LAYOUT = 12 };
static inline bool fx_shared_block(uint32_t version)
{
    return version == FX_BLOCK_SHARED || version == FX_BLOCK_FIDX;
}
enum { FX_DENSE_FILTER = 1, FX_DENSE_DIRECTORY = 2, FX_LAYOUT_FLAGS = 3 };
static inline bool fx_sealed(uint8_t version) { return version == FX_V5 || version == FX_V6; }
typedef struct fx_storage fx_storage;
fidx_status fx_storage_open(fx_storage **out, const char *path);
void fx_storage_retain(fx_storage *storage);
void fx_storage_release(fx_storage *storage);
uint64_t fx_storage_size(const fx_storage *storage);
fidx_status fx_storage_verify(const fx_storage *storage);
const uint8_t *fx_view(const fx_storage *storage, uint64_t at, size_t n);
fidx_status fx_access(const fx_storage *storage, uint64_t at, size_t n,
                      uint8_t *fallback, const uint8_t **view);
fidx_status fx_copy(const fx_storage *storage, uint64_t at, size_t n, void *to);
fidx_status fx_read_ranges(const fx_storage *storage, const fidx_io_range *ranges, size_t count);
fidx_status fx_block_open(fidx_block **out, fx_storage *storage, const uint8_t *source,
                          uint64_t *bytes);
fidx_status fx_reader_open(fidx_reader **out, fx_storage *storage, uint64_t at, uint64_t size,
                           const uint8_t *source, const char *column, uint64_t bytes, bool sealed);
fidx_status fx_reader_shared(fidx_reader **out, fx_storage *storage, const uint8_t *source,
                             const char *column, const uint8_t *record, const uint8_t *rows,
                             uint32_t groups, uint64_t bytes);
fidx_status fx_block_column(const fidx_block *block, const char *column, fidx_reader **out,
                            uint64_t bytes);
bool fx_avx2(void);
#if !defined(__FILC__) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define FX_X86_AVX2 1
#endif

typedef struct {
    bool sliced;
    int32_t offset;
    uint32_t length;
} fx_pipeline;

typedef struct {
    uint8_t *p;
    size_t n, capacity;
} fx_buf;

bool fx_parse(const char *text, fx_pipeline *pipeline);
bool fx_supports(fx_pipeline pipeline, fidx_predicate predicate, size_t size);
fidx_key_view fx_slice(fidx_key_view key, fx_pipeline pipeline);
uint64_t fx_hash(const void *key, size_t size, fx_pipeline pipeline, fidx_hash hash, uint64_t seed);
uint64_t fx_xxh64(const void *key, size_t size, uint64_t seed);
uint64_t fx_xxh3(const void *key, size_t size, uint64_t seed);
uint64_t fx_fnv(const void *key, size_t size, uint64_t seed);

static inline bool fx_valid_hash(unsigned id)
{
    return id == FIDX_HASH_FNV_MIX || id == FIDX_HASH_XXH64 || id == FIDX_HASH_XXH3_64;
}

static inline uint32_t fx_slots(uint32_t rows)
{
    return (uint32_t)((((uint64_t)rows * 11 / 10) + 7) & ~UINT64_C(7));
}

typedef struct { uint64_t reciprocal; uint32_t slots; } fx_slot_map;

static inline fx_slot_map fx_slot_map_for(uint32_t rows)
{
    uint32_t slots = fx_slots(rows);
    return (fx_slot_map){slots ? UINT64_MAX / slots + (UINT64_MAX % slots == slots - 1) : 0,
                         slots};
}

static inline uint64_t fx_mulhi(uint64_t x, uint64_t y)
{
#if defined(__SIZEOF_INT128__) && !defined(FIDX_PORTABLE_MULHI)
    __extension__ typedef unsigned __int128 fx_uint128;
    return (uint64_t)(((fx_uint128)x * y) >> 64);
#else
    const uint64_t xl = (uint32_t)x, xh = x >> 32, yl = (uint32_t)y, yh = y >> 32;
    const uint64_t a = xl * yl, b = xh * yl + (a >> 32);
    const uint64_t c = xl * yh + (uint32_t)b;
    return xh * yh + (b >> 32) + (c >> 32);
#endif
}

/* With a floor reciprocal the estimated quotient is exact or one too low. */
static inline uint32_t fx_slot(uint64_t hash, fx_slot_map map)
{
    uint64_t remaining = hash - fx_mulhi(hash, map.reciprocal) * map.slots;
    return (uint32_t)(remaining >= map.slots ? remaining - map.slots : remaining);
}

static inline bool fx_omit(uint32_t count, uint32_t rows)
{
    return (uint64_t)count * 100 > (uint64_t)rows * 3;
}

static inline uint32_t fx_ceil(uint32_t n, uint32_t d)
{
    return n / d + (n % d != 0);
}

enum {
    FX_ROAR_SHIFT = 16, FX_ROAR_SPAN = 1 << FX_ROAR_SHIFT,
    FX_ROAR_MAX = (FIDX_MAX_ROWS * 11u / 10u + 7u) / FX_ROAR_SPAN + 1u,
    FX_GROUP_TAG_SHIFT = 28, FX_GROUP_ORDINAL = (1u << FX_GROUP_TAG_SHIFT) - 1u,
    FX_GROUP_RAW = 0, FX_GROUP_ROARING = 1
};
_Static_assert(FIDX_MAX_GROUPS - 1 <= FX_GROUP_ORDINAL, "group ordinal must fit");

static inline size_t fx_bitmap_bytes(uint32_t slots)
{
    return slots / 8 + (size_t)fx_ceil(slots, FX_RANK) * 4;
}

size_t fx_roar_size(const uint32_t *cards, uint32_t blocks);
void fx_roar_encode(uint8_t *out, const uint32_t *counts, uint32_t slots,
                    const uint32_t *cards, uint32_t blocks);
bool fx_roar_decode(const uint8_t *p, size_t size, uint32_t slots,
                    uint32_t occupied, uint8_t *bitmap);

static inline uint32_t fx_u32(const uint8_t *p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t n;
    memcpy(&n, p, sizeof(n));
    return n;
#else
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
#endif
}

static inline uint64_t fx_u64(const uint8_t *p)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint64_t n;
    memcpy(&n, p, sizeof(n));
    return n;
#else
    return (uint64_t)fx_u32(p) | (uint64_t)fx_u32(p + 4) << 32;
#endif
}
void fx_put32(uint8_t *p, uint32_t n);
void fx_put64(uint8_t *p, uint64_t n);
bool fx_getvar(const uint8_t **p, const uint8_t *end, uint32_t *n);
uint32_t fx_crc(const uint8_t *p, size_t n);
uint32_t fx_crc_extend(uint32_t crc, const uint8_t *p, size_t n);
uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n);
uint32_t fx_crc32c_scalar(uint32_t crc, const uint8_t *p, size_t n);
uint32_t fx_identity(const uint8_t source[FIDX_SOURCE_BYTES], const char *column,
                     const char *pipeline, fidx_hash hash, uint64_t seed);
static inline uint32_t fx_version_identity(uint32_t crc, uint8_t version)
{
    return version == FX_V1 ? crc : fx_crc_extend(crc, &version, 1);
}
bool fx_grow(fx_buf *buf, size_t n);
bool fx_append(fx_buf *buf, const void *p, size_t n);
bool fx_var(fx_buf *buf, uint32_t n);
fidx_status fx_read(int fd, void *p, size_t n, uint64_t at);
bool fx_write(int fd, const void *p, size_t n, uint64_t at);
size_t fx_header_size(uint32_t groups, size_t column_len, size_t pipe_len);

/* Counts bits in [start, end); start must be 64-bit aligned. */
uint32_t fx_pop(const uint8_t *bits, uint32_t start, uint32_t end);
#endif
