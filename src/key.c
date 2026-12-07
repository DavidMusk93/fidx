#include "internal.h"

#include <limits.h>

static void skip_ws(const char **p)
{
    while (**p == ' ' || **p == '\t') ++*p;
}

static bool match_tok(const char **p, const char *tok)
{
    skip_ws(p);
    while (*tok) {
        if (**p != *tok) return false;
        ++*p;
        ++tok;
    }
    return true;
}

static bool parse_u32(const char **p, uint32_t max, uint32_t *out)
{
    skip_ws(p);
    if (**p < '0' || **p > '9') return false;
    uint32_t v = 0;
    do {
        uint32_t d = (uint32_t)(**p - '0');
        if (v > (max - d) / 10u) return false;
        v = v * 10u + d;
        ++*p;
    } while (**p >= '0' && **p <= '9');
    *out = v;
    return true;
}

bool fx_parse_pipeline(const char *text, fx_pipeline *out)
{
    if (!text || !match_tok(&text, "h") || !match_tok(&text, "(")) return false;
    *out = (fx_pipeline){0};
    skip_ws(&text);
    if (*text == 'r') {
        ++text;
    } else {
        if (!match_tok(&text, "sub") || !match_tok(&text, "(") ||
            !match_tok(&text, "r") || !match_tok(&text, ",")) return false;
        skip_ws(&text);
        bool neg = *text == '-';
        if (neg) ++text;
        uint32_t mag = 0, len = 0;
        if (!parse_u32(&text, (uint32_t)INT32_MAX, &mag) || (neg && !mag) ||
            !match_tok(&text, ",") || !parse_u32(&text, UINT32_MAX, &len) || !len ||
            !match_tok(&text, ")")) return false;
        out->sliced = true;
        out->offset = neg ? -(int32_t)mag : (int32_t)mag;
        out->length = len;
    }
    if (!match_tok(&text, ")")) return false;
    skip_ws(&text);
    return !*text;
}

bool fx_supports(fx_pipeline p, fidx_predicate pred, size_t key_size)
{
    return pred == FIDX_EQ ||
           (pred == FIDX_PREFIX && p.sliced && p.offset >= 0 &&
            key_size >= (uint64_t)(uint32_t)p.offset + p.length);
}

uint64_t fx_hash(const void *key, size_t size, fx_pipeline p, uint64_t seed)
{
    const uint8_t *bytes = (const uint8_t *)key;
    if (p.sliced) {
        size_t start;
        if (p.offset < 0) {
            uint32_t dist = (uint32_t)-p.offset;
            start = size > dist ? size - dist : 0;
        } else {
            start = (uint32_t)p.offset;
            if (start > size) start = size;
        }
        if (start) bytes += start;
        size -= start;
        if (size > p.length) size = p.length;
    }
    return fx_xxh3(bytes, size, seed);
}

const char *fidx_status_string(fidx_status status)
{
    switch (status) {
    case FIDX_OK:          return "ok";
    case FIDX_UNAVAILABLE: return "unavailable";
    case FIDX_INVALID:     return "invalid argument or state";
    case FIDX_IO:          return "I/O error";
    case FIDX_NOMEM:       return "out of memory";
    case FIDX_CORRUPT:     return "corrupt index";
    case FIDX_MISMATCH:    return "source, column, or row count mismatch";
    }
    return "unknown status";
}
