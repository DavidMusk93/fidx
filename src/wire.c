#include "internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "crc_table.inc"

uint32_t fx_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

uint64_t fx_u64(const uint8_t *p)
{
    return (uint64_t)fx_u32(p) | (uint64_t)fx_u32(p + 4) << 32;
}

void fx_put32(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(n >> (8 * i));
}

void fx_put64(uint8_t *p, uint64_t n)
{
    fx_put32(p, (uint32_t)n);
    fx_put32(p + 4, (uint32_t)(n >> 32));
}

bool fx_getvar(const uint8_t **p, const uint8_t *end, uint32_t *n)
{
    uint32_t result = 0;
    for (unsigned shift = 0; shift <= 28 && *p != end; shift += 7) {
        uint32_t b = *(*p)++;
        if (shift == 28 && b > 15) return false;
        result |= (b & 127) << shift;
        if (!(b & 128)) {
            if (shift && b == 0) return false;
            *n = result;
            return true;
        }
    }
    return false;
}

uint32_t fx_crc_extend(uint32_t crc, const uint8_t *p, size_t n)
{
    crc ^= UINT32_MAX;
    /* Linear CRC over eight byte positions; the first four overlap the
     * running remainder. Byte loads avoid alignment/host-order assumptions. */
    while (n >= 8) {
        uint32_t a = fx_u32(p) ^ crc;
        uint32_t b = fx_u32(p + 4);
        crc = crc_slices[7][a & 255] ^ crc_slices[6][(a >> 8) & 255] ^
              crc_slices[5][(a >> 16) & 255] ^ crc_slices[4][a >> 24] ^
              crc_slices[3][b & 255] ^ crc_slices[2][(b >> 8) & 255] ^
              crc_slices[1][(b >> 16) & 255] ^ crc_slices[0][b >> 24];
        p += 8;
        n -= 8;
    }
    for (size_t i = 0; i < n; ++i)
        crc = (crc >> 8) ^ crc_slices[0][(crc ^ p[i]) & 255];
    return crc ^ UINT32_MAX;
}

uint32_t fx_crc(const uint8_t *p, size_t n)
{
    return fx_crc_extend(0, p, n);
}

uint32_t fx_crc32c(uint32_t crc, const uint8_t *p, size_t n)
{
    static const uint32_t table[16] = {
        0x00000000u, 0x105ec76fu, 0x20bd8edeu, 0x30e349b1u,
        0x417b1dbcu, 0x5125dad3u, 0x61c69362u, 0x7198540du,
        0x82f63b78u, 0x92a8fc17u, 0xa24bb5a6u, 0xb21572c9u,
        0xc38d26c4u, 0xd3d3e1abu, 0xe330a81au, 0xf36e6f75u
    };
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ table[crc & 15];
        crc = (crc >> 4) ^ table[crc & 15];
    }
    return ~crc;
}

uint32_t fx_identity(const uint8_t source[FIDX_SOURCE_BYTES], const char *column,
                     const char *pipeline, fidx_hash hash, uint64_t seed)
{
    uint8_t fields[16];
    size_t name_len = strlen(column), pipe_len = strlen(pipeline);
    fx_put64(fields, seed);
    fx_put32(fields + 8, (uint32_t)name_len);
    fx_put32(fields + 12, (uint32_t)pipe_len);
    uint32_t crc = fx_crc(source, FIDX_SOURCE_BYTES);
    crc = fx_crc_extend(crc, fields, sizeof(fields));
    crc = fx_crc_extend(crc, (const uint8_t *)column, name_len);
    crc = fx_crc_extend(crc, (const uint8_t *)pipeline, pipe_len);
    if (hash == FIDX_HASH_FNV_MIX) return crc; /* Keep existing v1 files readable. */
    uint8_t id = (uint8_t)hash;
    return fx_crc_extend(crc, &id, 1);
}

bool fx_grow(fx_buf *buf, size_t n)
{
    if (n > SIZE_MAX - buf->n) return false;
    size_t need = buf->n + n;
    if (need <= buf->capacity) return true;
    size_t capacity = buf->capacity ? buf->capacity : 256;
    while (capacity < need) {
        if (capacity > SIZE_MAX / 2) {
            capacity = need;
            break;
        }
        capacity *= 2;
    }
    uint8_t *p = realloc(buf->p, capacity);
    if (!p) return false;
    buf->p = p;
    buf->capacity = capacity;
    return true;
}

bool fx_append(fx_buf *buf, const void *p, size_t n)
{
    if (!n) return true;
    if (!fx_grow(buf, n)) return false;
    memcpy(buf->p + buf->n, p, n);
    buf->n += n;
    return true;
}

bool fx_var(fx_buf *buf, uint32_t n)
{
    if (buf->capacity - buf->n < 5 && !fx_grow(buf, 5)) return false;
    while (n >= 128) {
        buf->p[buf->n++] = (uint8_t)((n & 127) | 128);
        n >>= 7;
    }
    buf->p[buf->n++] = (uint8_t)n;
    return true;
}

fidx_status fx_read(int fd, void *p, size_t n, uint64_t at)
{
    uint8_t *buf = p;
    if (at > INT64_MAX || (uint64_t)n > INT64_MAX - at) return FIDX_CORRUPT;
    while (n) {
        size_t take = n > INT_MAX ? INT_MAX : n;
        ssize_t got = pread(fd, buf, take, (off_t)at);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return got == 0 ? FIDX_CORRUPT : FIDX_IO;
        buf += got;
        at += (uint64_t)got;
        n -= (size_t)got;
    }
    return FIDX_OK;
}

bool fx_write(int fd, const void *p, size_t n, uint64_t at)
{
    const uint8_t *buf = p;
    if (at > INT64_MAX || (uint64_t)n > INT64_MAX - at) return false;
    while (n) {
        size_t take = n > INT_MAX ? INT_MAX : n;
        ssize_t put = pwrite(fd, buf, take, (off_t)at);
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) return false;
        buf += put;
        at += (uint64_t)put;
        n -= (size_t)put;
    }
    return true;
}

size_t fx_header_size(uint32_t groups, size_t column_len, size_t pipe_len)
{
    uint64_t size = FX_HEADER + (uint64_t)column_len + 4 + pipe_len + (uint64_t)groups * 9 + FX_CRC;
    return size <= UINT32_MAX && size <= SIZE_MAX ? (size_t)size : 0;
}

uint32_t fx_pop(const uint8_t *bits, uint32_t start, uint32_t end)
{
    uint32_t n = 0;
    while (end - start >= 64) {
        uint64_t word;
        memcpy(&word, bits + start / 8, sizeof(word));
        n += (uint32_t)__builtin_popcountll(word);
        start += 64;
    }
    while (end - start >= 8) {
        n += (uint32_t)__builtin_popcount(bits[start / 8]);
        start += 8;
    }
    if (end != start) n += (uint32_t)__builtin_popcount(bits[start / 8] & ((1u << (end - start)) - 1));
    return n;
}

const char *fidx_status_string(fidx_status status)
{
    switch (status) {
    case FIDX_OK: return "ok";
    case FIDX_UNAVAILABLE: return "unavailable";
    case FIDX_INVALID: return "invalid argument or writer state";
    case FIDX_IO: return "I/O failure";
    case FIDX_NOMEM: return "out of memory";
    case FIDX_CORRUPT: return "invalid sidecar";
    case FIDX_MISMATCH: return "source, column, or row count mismatch";
    }
    return "unknown status";
}
