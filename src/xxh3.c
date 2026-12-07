/* Seeded XXH3-64, adapted from xxHash 0.8.3 (Copyright 2012-2023 Yann Collet).
 * BSD-2-Clause; see docs/xxhash-license.txt. No external header or library. */
#include "internal.h"

#define P1 UINT64_C(0x9e3779b185ebca87)
#define P2 UINT64_C(0xc2b2ae3d27d4eb4f)
#define P3 UINT64_C(0x165667b19e3779f9)
#define P4 UINT64_C(0x85ebca77c2b2ae63)
#define P5 UINT64_C(0x27d4eb2f165667c5)
#define Q1 UINT32_C(0x9e3779b1)
#define Q2 UINT32_C(0x85ebca77)
#define Q3 UINT32_C(0xc2b2ae3d)

static const uint8_t secret[192] = {
    0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
    0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
    0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
    0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
    0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb, 0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3,
    0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
    0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d,
    0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31, 0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64,
    0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
    0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e,
    0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc, 0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce,
    0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e
};

static inline uint32_t swap32(uint32_t n)
{
    return (n << 24) | ((n & 0xff00u) << 8) | ((n >> 8) & 0xff00u) | (n >> 24);
}

static inline uint64_t swap64(uint64_t n)
{
    return ((uint64_t)swap32((uint32_t)n) << 32) | swap32((uint32_t)(n >> 32));
}

static inline uint64_t fold_product(uint64_t a, uint64_t b)
{
#if defined(__SIZEOF_INT128__)
    __uint128_t product = (__uint128_t)a * b;
    return (uint64_t)product ^ (uint64_t)(product >> 64);
#else
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t low = a0 * b0, cross0 = a0 * b1, cross1 = a1 * b0;
    uint64_t mid = (low >> 32) + (uint32_t)cross0 + (uint32_t)cross1;
    uint64_t high = a1 * b1 + (cross0 >> 32) + (cross1 >> 32) + (mid >> 32);
    return a * b ^ high;
#endif
}

static inline uint64_t legacy_mix(uint64_t h)
{
    h = (h ^ (h >> 33)) * P2;
    h = (h ^ (h >> 29)) * P3;
    return h ^ (h >> 32);
}

static inline uint64_t mix(uint64_t h)
{
    h = (h ^ (h >> 37)) * UINT64_C(0x165667919e3779f9);
    return h ^ (h >> 32);
}

static inline uint64_t mix_chunk(const uint8_t *p, const uint8_t *key, uint64_t seed)
{
    return fold_product(fx_u64(p) ^ (fx_u64(key) + seed),
                        fx_u64(p + 8) ^ (fx_u64(key + 8) - seed));
}

static inline void stripe(uint64_t acc[8], const uint8_t *p, const uint8_t *key)
{
    for (unsigned i = 0; i < 8; ++i) {
        uint64_t word = fx_u64(p + 8 * i);
        uint64_t keyed = word ^ fx_u64(key + 8 * i);
        acc[i ^ 1] += word;
        acc[i] += (uint64_t)(uint32_t)keyed * (keyed >> 32);
    }
}

static uint64_t hash_long(const uint8_t *p, size_t n, uint64_t seed)
{
    uint8_t seeded[sizeof(secret)];
    const uint8_t *key = secret, *tail = p + n - 64;
    if (seed) {
        for (unsigned i = 0; i < sizeof(secret); i += 16) {
            fx_put64(seeded + i, fx_u64(secret + i) + seed);
            fx_put64(seeded + i + 8, fx_u64(secret + i + 8) - seed);
        }
        key = seeded;
    }
    uint64_t acc[8] = {Q3, P1, P2, P3, P4, Q2, P5, Q1};
    size_t remaining = n - 1;
    while (remaining >= 1024) {
        for (unsigned i = 0; i < 16; ++i) stripe(acc, p + 64 * i, key + 8 * i);
        for (unsigned i = 0; i < 8; ++i)
            acc[i] = (acc[i] ^ (acc[i] >> 47) ^ fx_u64(key + 128 + 8 * i)) * Q1;
        p += 1024;
        remaining -= 1024;
    }
    for (size_t i = 0; i < remaining / 64; ++i) stripe(acc, p + 64 * i, key + 8 * i);
    stripe(acc, tail, key + 121);
    uint64_t hash = n * P1;
    for (unsigned i = 0; i < 8; i += 2)
        hash += fold_product(acc[i] ^ fx_u64(key + 11 + 8 * i),
                             acc[i + 1] ^ fx_u64(key + 19 + 8 * i));
    return mix(hash);
}

uint64_t fx_xxh3(const void *data, size_t n, uint64_t seed)
{
    const uint8_t *p = data;
    if (n <= 16) {
        if (n > 8) {
            uint64_t first = fx_u64(p) ^ ((fx_u64(secret + 24) ^ fx_u64(secret + 32)) + seed);
            uint64_t last = fx_u64(p + n - 8) ^ ((fx_u64(secret + 40) ^ fx_u64(secret + 48)) - seed);
            return mix(n + swap64(first) + last + fold_product(first, last));
        }
        if (n >= 4) {
            seed ^= (uint64_t)swap32((uint32_t)seed) << 32;
            uint64_t pair = ((uint64_t)fx_u32(p) << 32) | fx_u32(p + n - 4);
            uint64_t h = pair ^ ((fx_u64(secret + 8) ^ fx_u64(secret + 16)) - seed);
            h ^= ((h << 49) | (h >> 15)) ^ ((h << 24) | (h >> 40));
            h *= UINT64_C(0x9fb21c651e98df25);
            h ^= (h >> 35) + n;
            h *= UINT64_C(0x9fb21c651e98df25);
            return h ^ (h >> 28);
        }
        if (n) {
            uint32_t combined = ((uint32_t)p[n / 2] << 24) | ((uint32_t)p[0] << 16) |
                                ((uint32_t)n << 8) | p[n - 1];
            return legacy_mix(combined ^ ((fx_u32(secret) ^ fx_u32(secret + 4)) + seed));
        }
        return legacy_mix(seed ^ fx_u64(secret + 56) ^ fx_u64(secret + 64));
    }
    uint64_t h = n * P1;
    if (n <= 128) {
        h += mix_chunk(p, secret, seed) + mix_chunk(p + n - 16, secret + 16, seed);
        if (n > 32) {
            h += mix_chunk(p + 16, secret + 32, seed) +
                 mix_chunk(p + n - 32, secret + 48, seed);
            if (n > 64) {
                h += mix_chunk(p + 32, secret + 64, seed) +
                     mix_chunk(p + n - 48, secret + 80, seed);
                if (n > 96)
                    h += mix_chunk(p + 48, secret + 96, seed) +
                         mix_chunk(p + n - 64, secret + 112, seed);
            }
        }
        return mix(h);
    }
    if (n > 240) return hash_long(p, n, seed);
    for (size_t i = 0; i < 128; i += 16) h += mix_chunk(p + i, secret + i, seed);
    h = mix(h);
    for (size_t i = 128; i + 16 <= n; i += 16) h += mix_chunk(p + i, secret + i - 125, seed);
    return mix(h + mix_chunk(p + n - 16, secret + 119, seed));
}
