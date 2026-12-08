#include "internal.h"

#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

bool fx_buf_grow(fx_buf *b, size_t extra)
{
    if (extra > SIZE_MAX - b->n) return false;
    size_t need = b->n + extra;
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    uint8_t *p = realloc(b->p, cap);
    if (!p) return false;
    b->p = p;
    b->cap = cap;
    return true;
}

bool fx_buf_append(fx_buf *b, const void *src, size_t n)
{
    if (!n) return true;
    if (!fx_buf_grow(b, n)) return false;
    memcpy(b->p + b->n, src, n);
    b->n += n;
    return true;
}

static uint32_t choose_seg_len(uint32_t n)
{
    if (n <= 32u) return 4u;
    double l = floor(log((double)n) / log(3.33) + 2.25);
    unsigned p = l < 2.0 ? 2u : (l > 18.0 ? 18u : (unsigned)l);
    return 1u << p;
}

static double size_factor(uint32_t n)
{
    if (n < 64u) return 1.35;
    double f = 0.875 + 0.25 * (log(1000000.0) / log((double)n));
    return f < 1.125 ? 1.125 : (f > 1.35 ? 1.35 : f);
}

/* Linear-time 3-wise Binary Fuse Map builder:
 * Stores (fp10 << 6) | payload6 in u16[capacity] (~2.25 B/distinct key!). */
bool fx_fuse_build(const fx_kv *kvs, uint32_t n, uint16_t **table_out,
                   uint32_t *seg_len_out, uint32_t *seg_count_out, uint32_t *seed_out)
{
    *table_out = NULL;
    *seg_len_out = *seg_count_out = *seed_out = 0u;
    if (!n) return true;

    uint32_t seg_len = choose_seg_len(n);
    uint32_t target = (uint32_t)((double)n * size_factor(n)) + 2u * seg_len;
    uint32_t seg_count = (target + seg_len - 1u) / seg_len;
    if (seg_count < 3u) seg_count = 3u;

    uint32_t *order_idx = malloc((size_t)n * sizeof(*order_idx));
    uint32_t *order_pos = malloc((size_t)n * sizeof(*order_pos));
    if (!order_idx || !order_pos) { free(order_idx); free(order_pos); return false; }

    for (uint32_t attempt = 0; attempt < 64u; ++attempt) {
        if (attempt > 0u && (attempt % 8u) == 0u) ++seg_count;
        uint32_t cap = seg_len * seg_count;
        uint32_t *t2count = calloc(cap, sizeof(*t2count));
        uint32_t *t2xor   = calloc(cap, sizeof(*t2xor));
        uint32_t *alone   = malloc((size_t)cap * sizeof(*alone));
        if (!t2count || !t2xor || !alone) {
            free(t2count); free(t2xor); free(alone);
            free(order_idx); free(order_pos);
            return false;
        }

        uint32_t seed = attempt + 1u;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t h0, h1, h2;
            fx_fuse_locs(kvs[i].hash, seed, seg_len, seg_count, &h0, &h1, &h2);
            ++t2count[h0]; t2xor[h0] ^= i;
            ++t2count[h1]; t2xor[h1] ^= i;
            ++t2count[h2]; t2xor[h2] ^= i;
        }

        uint32_t qsize = 0;
        for (uint32_t pos = 0; pos < cap; ++pos)
            if (t2count[pos] == 1u) alone[qsize++] = pos;

        uint32_t stack = 0;
        while (qsize > 0u) {
            uint32_t pos = alone[--qsize];
            if (t2count[pos] != 1u) continue;
            uint32_t idx = t2xor[pos];
            order_idx[stack] = idx;
            order_pos[stack] = pos;
            ++stack;
            uint32_t h0, h1, h2;
            fx_fuse_locs(kvs[idx].hash, seed, seg_len, seg_count, &h0, &h1, &h2);
            if (--t2count[h0] == 1u) alone[qsize++] = h0;
            t2xor[h0] ^= idx;
            if (--t2count[h1] == 1u) alone[qsize++] = h1;
            t2xor[h1] ^= idx;
            if (--t2count[h2] == 1u) alone[qsize++] = h2;
            t2xor[h2] ^= idx;
        }

        free(t2count); free(t2xor); free(alone);

        if (stack == n) {
            uint16_t *tbl = calloc(cap, sizeof(*tbl));
            if (!tbl) { free(order_idx); free(order_pos); return false; }
            for (uint32_t s = n; s > 0u; --s) {
                uint32_t idx = order_idx[s - 1u];
                uint32_t pos = order_pos[s - 1u];
                uint64_t m = kvs[idx].mask;
                uint32_t p6 = (__builtin_popcountll(m) == 1)
                                  ? (uint32_t)__builtin_ctzll(m)
                                  : FX_OVERFLOW_TAG;
                uint16_t val = (uint16_t)((fx_fp10(kvs[idx].hash) << 6) | (p6 & 63u));
                uint32_t h0, h1, h2;
                fx_fuse_locs(kvs[idx].hash, seed, seg_len, seg_count, &h0, &h1, &h2);
                tbl[pos] = (uint16_t)(val ^ tbl[h0] ^ tbl[h1] ^ tbl[h2]);
            }
            free(order_idx); free(order_pos);
            *table_out = tbl;
            *seg_len_out = seg_len;
            *seg_count_out = seg_count;
            *seed_out = seed;
            return true;
        }
    }

    free(order_idx); free(order_pos);
    return false;
}

/* ---- Standalone SHA-256 for fast Parquet EOF footer identity (<0.8 ms) ---- */

typedef struct {
    uint32_t s[8];
    uint64_t total;
    uint8_t buf[64];
    size_t fill;
} fx_sha256;

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(fx_sha256 *ctx, const uint8_t b[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (unsigned i = 0; i < 16u; ++i)
        w[i] = ((uint32_t)b[4 * i] << 24) | ((uint32_t)b[4 * i + 1] << 16) |
               ((uint32_t)b[4 * i + 2] << 8) | (uint32_t)b[4 * i + 3];
    for (unsigned i = 16u; i < 64u; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->s[0], bb = ctx->s[1], c = ctx->s[2], d = ctx->s[3];
    uint32_t e = ctx->s[4], f = ctx->s[5], g = ctx->s[6], h = ctx->s[7];
    for (unsigned i = 0; i < 64u; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = bb; bb = a; a = t1 + t2;
    }
    ctx->s[0] += a; ctx->s[1] += bb; ctx->s[2] += c; ctx->s[3] += d;
    ctx->s[4] += e; ctx->s[5] += f; ctx->s[6] += g; ctx->s[7] += h;
}

static void sha256_init(fx_sha256 *ctx)
{
    ctx->s[0] = 0x6a09e667u; ctx->s[1] = 0xbb67ae85u; ctx->s[2] = 0x3c6ef372u; ctx->s[3] = 0xa54ff53au;
    ctx->s[4] = 0x510e527fu; ctx->s[5] = 0x9b05688cu; ctx->s[6] = 0x1f83d9abu; ctx->s[7] = 0x5be0cd19u;
    ctx->total = 0; ctx->fill = 0;
}

static void sha256_update(fx_sha256 *ctx, const uint8_t *p, size_t n)
{
    ctx->total += n;
    while (n) {
        size_t take = 64u - ctx->fill;
        if (take > n) take = n;
        memcpy(ctx->buf + ctx->fill, p, take);
        ctx->fill += take; p += take; n -= take;
        if (ctx->fill == 64u) { sha256_block(ctx, ctx->buf); ctx->fill = 0; }
    }
}

static void sha256_final(fx_sha256 *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->total * 8u;
    uint8_t pad = 0x80u, zero = 0;
    sha256_update(ctx, &pad, 1);
    while (ctx->fill != 56u) sha256_update(ctx, &zero, 1);
    uint8_t len_be[8];
    for (unsigned i = 0; i < 8u; ++i) len_be[i] = (uint8_t)(bits >> (56u - 8u * i));
    sha256_update(ctx, len_be, 8);
    for (unsigned i = 0; i < 8u; ++i) {
        out[4 * i + 0] = (uint8_t)(ctx->s[i] >> 24);
        out[4 * i + 1] = (uint8_t)(ctx->s[i] >> 16);
        out[4 * i + 2] = (uint8_t)(ctx->s[i] >> 8);
        out[4 * i + 3] = (uint8_t)(ctx->s[i]);
    }
}

fidx_status fidx_parquet_identity(const char *parquet_path, uint8_t out[FIDX_SOURCE_BYTES])
{
    if (!parquet_path || !out) return FIDX_INVALID;
    int fd = open(parquet_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 12) {
        close(fd); return FIDX_CORRUPT;
    }
    uint64_t file_size = (uint64_t)st.st_size;
    size_t tail_len = file_size < 65536u ? (size_t)file_size : 65536u;
    uint8_t *buf = malloc(tail_len);
    if (!buf) { close(fd); return FIDX_NOMEM; }
    ssize_t got = pread(fd, buf, tail_len, (off_t)(file_size - tail_len));
    if (got != (ssize_t)tail_len) { free(buf); close(fd); return FIDX_IO; }
    if (memcmp(buf + tail_len - 4, "PAR1", 4) != 0) { free(buf); close(fd); return FIDX_CORRUPT; }
    uint32_t footer_len = fx_u32(buf + tail_len - 8);
    if (footer_len > file_size - 12u) { free(buf); close(fd); return FIDX_CORRUPT; }

    const uint8_t *footer = NULL;
    uint8_t *big_footer = NULL;
    if ((uint64_t)footer_len + 8u <= tail_len) {
        footer = buf + tail_len - 8u - footer_len;
    } else {
        big_footer = malloc(footer_len);
        if (!big_footer) { free(buf); close(fd); return FIDX_NOMEM; }
        got = pread(fd, big_footer, footer_len, (off_t)(file_size - 8u - footer_len));
        if (got != (ssize_t)footer_len) { free(big_footer); free(buf); close(fd); return FIDX_IO; }
        footer = big_footer;
    }
    close(fd);

    uint8_t sz_le[8], fl_le[4];
    fx_put64(sz_le, file_size);
    fx_put32(fl_le, footer_len);
    fx_sha256 sha;
    sha256_init(&sha);
    sha256_update(&sha, sz_le, 8);
    sha256_update(&sha, footer, footer_len);
    sha256_update(&sha, fl_le, 4);
    sha256_final(&sha, out);
    free(big_footer);
    free(buf);
    return FIDX_OK;
}
