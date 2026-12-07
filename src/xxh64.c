/*
 * Independent implementation of Yann Collet's public XXH64 specification
 * (section "XXH64 Algorithm Description", spec v0.2.0, xxHash tag v0.8.3).
 * https://github.com/Cyan4973/xxHash/blob/v0.8.3/doc/xxhash_spec.md#xxh64-algorithm-description
 * No upstream C source is included.
 */
#include "internal.h"

#include <limits.h>
#include <string.h>

#if CHAR_BIT != 8
#error "fx_xxh64 requires 8-bit bytes"
#endif

static const uint64_t fx_xxh64_p1 = UINT64_C(0x9e3779b185ebca87);
static const uint64_t fx_xxh64_p2 = UINT64_C(0xc2b2ae3d27d4eb4f);
static const uint64_t fx_xxh64_p3 = UINT64_C(0x165667b19e3779f9);
static const uint64_t fx_xxh64_p4 = UINT64_C(0x85ebca77c2b2ae63);
static const uint64_t fx_xxh64_p5 = UINT64_C(0x27d4eb2f165667c5);

static inline uint32_t fx_xxh64_load32(const unsigned char *p)
{
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint32_t value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap32(value);
#else
    return value;
#endif
#else
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
#endif
}

static inline uint64_t fx_xxh64_load64(const unsigned char *p)
{
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    uint64_t value;
    memcpy(&value, p, sizeof(value));
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return __builtin_bswap64(value);
#else
    return value;
#endif
#else
    return (uint64_t)fx_xxh64_load32(p) |
           ((uint64_t)fx_xxh64_load32(p + 4) << 32);
#endif
}

/* All callers use a fixed rotation strictly between 0 and 64. */
static inline uint64_t fx_xxh64_rotl(uint64_t value, unsigned shift)
{
    return (value << shift) | (value >> (64u - shift));
}

static inline uint64_t fx_xxh64_round(uint64_t acc, uint64_t lane)
{
    return fx_xxh64_rotl(acc + lane * fx_xxh64_p2, 31) * fx_xxh64_p1;
}

static inline uint64_t fx_xxh64_merge(uint64_t hash, uint64_t acc)
{
    return (hash ^ fx_xxh64_round(0, acc)) * fx_xxh64_p1 + fx_xxh64_p4;
}

uint64_t fx_xxh64(const void *data, size_t len, uint64_t seed)
{
    const unsigned char *p = data;
    size_t remaining = len;
    uint64_t hash;

    if (remaining >= 32) {
        uint64_t a = seed + fx_xxh64_p1 + fx_xxh64_p2;
        uint64_t b = seed + fx_xxh64_p2;
        uint64_t c = seed;
        uint64_t d = seed - fx_xxh64_p1;
        do {
            a = fx_xxh64_round(a, fx_xxh64_load64(p));
            b = fx_xxh64_round(b, fx_xxh64_load64(p + 8));
            c = fx_xxh64_round(c, fx_xxh64_load64(p + 16));
            d = fx_xxh64_round(d, fx_xxh64_load64(p + 24));
            p += 32;
            remaining -= 32;
        } while (remaining >= 32);
        hash = fx_xxh64_rotl(a, 1) + fx_xxh64_rotl(b, 7) +
               fx_xxh64_rotl(c, 12) + fx_xxh64_rotl(d, 18);
        hash = fx_xxh64_merge(hash, a);
        hash = fx_xxh64_merge(hash, b);
        hash = fx_xxh64_merge(hash, c);
        hash = fx_xxh64_merge(hash, d);
    } else {
        hash = seed + fx_xxh64_p5;
    }
    hash += (uint64_t)len;

    while (remaining >= 8) {
        hash ^= fx_xxh64_round(0, fx_xxh64_load64(p));
        hash = fx_xxh64_rotl(hash, 27) * fx_xxh64_p1 + fx_xxh64_p4;
        p += 8;
        remaining -= 8;
    }
    if (remaining >= 4) {
        hash ^= (uint64_t)fx_xxh64_load32(p) * fx_xxh64_p1;
        hash = fx_xxh64_rotl(hash, 23) * fx_xxh64_p2 + fx_xxh64_p3;
        p += 4;
        remaining -= 4;
    }
    while (remaining != 0) {
        hash ^= (uint64_t)*p++ * fx_xxh64_p5;
        hash = fx_xxh64_rotl(hash, 11) * fx_xxh64_p1;
        --remaining;
    }

    hash ^= hash >> 33;
    hash *= fx_xxh64_p2;
    hash ^= hash >> 29;
    hash *= fx_xxh64_p3;
    return hash ^ (hash >> 32);
}
