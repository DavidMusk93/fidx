#include "internal.h"

#include <limits.h>

static void spaces(const char **p)
{
    while (**p == ' ' || **p == '\t') ++*p;
}

static bool token(const char **p, const char *text)
{
    spaces(p);
    while (*text) {
        if (**p != *text) return false;
        ++*p;
        ++text;
    }
    return true;
}

static bool number(const char **p, uint32_t max, uint32_t *out)
{
    spaces(p);
    if (**p < '0' || **p > '9') return false;
    uint32_t value = 0;
    do {
        uint32_t digit = (uint32_t)(**p - '0');
        if (value > (max - digit) / 10) return false;
        value = value * 10 + digit;
        ++*p;
    } while (**p >= '0' && **p <= '9');
    *out = value;
    return true;
}

bool fx_parse(const char *text, fx_pipeline *pipeline)
{
    if (!text || !token(&text, "h") || !token(&text, "(")) return false;
    *pipeline = (fx_pipeline){0};
    spaces(&text);
    if (*text == 'r') {
        ++text;
    } else {
        if (!token(&text, "sub") || !token(&text, "(") ||
            !token(&text, "r") || !token(&text, ",")) return false;
        spaces(&text);
        bool negative = *text == '-';
        if (negative) ++text;
        uint32_t magnitude, length;
        if (!number(&text, INT32_MAX, &magnitude) || (negative && !magnitude) ||
            !token(&text, ",") || !number(&text, UINT32_MAX, &length) || !length ||
            !token(&text, ")")) return false;
        pipeline->sliced = true;
        pipeline->offset = negative ? -(int32_t)magnitude : (int32_t)magnitude;
        pipeline->length = length;
    }
    if (!token(&text, ")")) return false;
    spaces(&text);
    return !*text;
}

bool fx_supports(fx_pipeline pipeline, fidx_predicate predicate, size_t size)
{
    return predicate == FIDX_EQ ||
           (predicate == FIDX_PREFIX && pipeline.sliced && pipeline.offset >= 0 &&
            size >= (uint64_t)(uint32_t)pipeline.offset + pipeline.length);
}

static uint64_t avalanche(uint64_t n)
{
    n ^= n >> 30;
    n *= UINT64_C(0xbf58476d1ce4e5b9);
    n ^= n >> 27;
    n *= UINT64_C(0x94d049bb133111eb);
    return n ^ (n >> 31);
}

fidx_key_view fx_slice(fidx_key_view key, fx_pipeline pipeline)
{
    if (pipeline.sliced) {
        size_t start;
        if (pipeline.offset < 0) {
            uint32_t distance = (uint32_t)-pipeline.offset;
            start = key.size > distance ? key.size - distance : 0;
        } else {
            start = (uint32_t)pipeline.offset;
            if (start > key.size) start = key.size;
        }
        if (start) key.data = (const uint8_t *)key.data + start;
        key.size -= start;
        if (key.size > pipeline.length) key.size = pipeline.length;
    }
    return key;
}

uint64_t fx_fnv(const void *key, size_t size, uint64_t seed)
{
    const uint8_t *p = key;
    uint64_t h = UINT64_C(0xcbf29ce484222325) ^ seed;
    for (size_t i = 0; i < size; ++i)
        h = (h ^ p[i]) * UINT64_C(0x100000001b3);
    return avalanche(h);
}

uint64_t fx_hash(const void *key, size_t size, fx_pipeline pipeline, fidx_hash hash, uint64_t seed)
{
    fidx_key_view view = fx_slice((fidx_key_view){key, size}, pipeline);
    if (hash == FIDX_HASH_XXH64) return fx_xxh64(view.data, view.size, seed);
    if (hash == FIDX_HASH_XXH3_64) return fx_xxh3(view.data, view.size, seed);
    return fx_fnv(view.data, view.size, seed);
}
