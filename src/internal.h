#ifndef FIDX_INTERNAL_H
#define FIDX_INTERNAL_H

#include "fidx.h"
#include <stdbool.h>
#include <stdint.h>

enum {
    FX_VERSION = 1, FX_REP = 1,
    FX_HEADER = 72, FX_GROUP_HEADER = 16, FX_CRC = 4,
    FX_RANK = 512, FX_STRIDE = 32, FX_COLUMN_MAX = 4096, FX_PIPE_MAX = 64
};

/* A block package carries complete v1 column members. */
enum { FX_BLOCK_PREFIX = 48, FX_BLOCK_ENTRY = 20, FX_BLOCK_COLUMNS = 1024,
       FX_BLOCK_HEADER_MAX = 8 * 1024 * 1024 };
fidx_status fx_block_member(int fd, uint64_t file_size, const uint8_t *prefix,
                            const uint8_t source[FIDX_SOURCE_BYTES], const char *column,
                            uint64_t *start, uint64_t *size, uint64_t *bytes_read);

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
uint64_t fx_hash(const void *key, size_t size, fx_pipeline pipeline, fidx_hash hash, uint64_t seed);
uint64_t fx_xxh64(const void *key, size_t size, uint64_t seed);

static inline bool fx_valid_hash(unsigned id)
{
    return id == FIDX_HASH_FNV_MIX || id == FIDX_HASH_XXH64;
}

static inline uint32_t fx_slots(uint32_t rows)
{
    return (uint32_t)((((uint64_t)rows * 11 / 10) + 7) & ~UINT64_C(7));
}

static inline bool fx_omit(uint32_t count, uint32_t rows)
{
    return (uint64_t)count * 100 > (uint64_t)rows * 3;
}

static inline uint32_t fx_ceil(uint32_t n, uint32_t d)
{
    return n / d + (n % d != 0);
}

uint32_t fx_u32(const uint8_t *p);
uint64_t fx_u64(const uint8_t *p);
void fx_put32(uint8_t *p, uint32_t n);
void fx_put64(uint8_t *p, uint64_t n);
bool fx_getvar(const uint8_t **p, const uint8_t *end, uint32_t *n);
uint32_t fx_crc(const uint8_t *p, size_t n);
uint32_t fx_crc_extend(uint32_t crc, const uint8_t *p, size_t n);
uint32_t fx_identity(const uint8_t source[FIDX_SOURCE_BYTES], const char *column,
                     const char *pipeline, fidx_hash hash, uint64_t seed);
bool fx_grow(fx_buf *buf, size_t n);
bool fx_append(fx_buf *buf, const void *p, size_t n);
bool fx_var(fx_buf *buf, uint32_t n);
fidx_status fx_read(int fd, void *p, size_t n, uint64_t at);
bool fx_write(int fd, const void *p, size_t n, uint64_t at);
size_t fx_header_size(uint32_t groups, size_t column_len, size_t pipe_len);

/* Counts bits in [start, end); start must be 64-bit aligned. */
uint32_t fx_pop(const uint8_t *bits, uint32_t start, uint32_t end);
#endif
