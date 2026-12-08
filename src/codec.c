#include "internal.h"

#include <emmintrin.h>
#include <fcntl.h>
#include <immintrin.h>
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

uint32_t fx_bucket_count_for(uint32_t distinct)
{
    uint32_t n = FX_MIN_BUCKETS;
    /* 90% max load factor with 16-way buckets: avg probe length ~1.03 buckets. */
    while ((uint64_t)n * FX_BUCKET_SLOTS * 90u < (uint64_t)distinct * 100u) n *= 2u;
    return n;
}

__attribute__((target("avx2")))
static unsigned match_mask_avx2(const uint8_t *tag_block32, uint16_t fp)
{
    __m256i key = _mm256_set1_epi16((short)fp);
    __m256i vec = _mm256_loadu_si256((const __m256i_u *)(const void *)tag_block32);
    return (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi16(vec, key)) & 0x55555555u;
}

static unsigned match_mask_sse2(const uint8_t *tag_block32, uint16_t fp)
{
    __m128i key = _mm_set1_epi16((short)fp);
    __m128i lo = _mm_loadu_si128((const __m128i *)(const void *)tag_block32);
    __m128i hi = _mm_loadu_si128((const __m128i *)(const void *)(tag_block32 + 16));
    unsigned m0 = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi16(lo, key)) & 0x5555u;
    unsigned m1 = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi16(hi, key)) & 0x5555u;
    return m0 | (m1 << 16);
}

unsigned fx_tag_match_mask(const uint8_t *tag_block32, uint16_t fp)
{
    return fx_has_avx2() ? match_mask_avx2(tag_block32, fp) : match_mask_sse2(tag_block32, fp);
}

/* ---- Entropy-coded Postings:
 *  - Short (2 <= K < 128): 1-byte header [count (2..127)] + StreamVByte deltas (ZERO 16B header waste!)
 *  - Long  (K >= 128):     1-byte marker [0x80] + 16B skip header (rem, last, prev, next_ref)
 *                          + 4-lane BP128 (if take==128) or StreamVByte tail (if take<128) ---- */

static unsigned bit_width32(uint32_t v)
{
    return v ? (unsigned)(32 - __builtin_clz(v)) : 1u;
}

static size_t encode_svb(uint8_t *dst, const uint32_t *deltas, uint32_t count)
{
    uint32_t ctrl_bytes = fx_ceil(count, 4u);
    uint8_t *ctrl = dst;
    uint8_t *data = dst + ctrl_bytes;
    memset(ctrl, 0, ctrl_bytes);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = deltas[i];
        unsigned len = v <= 0xffu ? 1u : (v <= 0xffffu ? 2u : (v <= 0xffffffu ? 3u : 4u));
        ctrl[i >> 2] |= (uint8_t)((len - 1u) << ((i & 3u) * 2u));
        for (unsigned b = 0; b < len; ++b) *data++ = (uint8_t)(v >> (8u * b));
    }
    return (size_t)(data - dst);
}

static size_t encode_bp128(uint8_t *dst, const uint32_t *deltas)
{
    uint32_t max_d = 0;
    for (uint32_t i = 0; i < FX_FRAME_ROWS; ++i) max_d |= deltas[i];
    unsigned w = bit_width32(max_d);
    if (w > 24u) w = 24u;
    dst[0] = (uint8_t)w;
    uint8_t *out = dst + 1;
    uint32_t lanes[4][32];
    for (uint32_t widx = 0; widx < w; ++widx)
        lanes[0][widx] = lanes[1][widx] = lanes[2][widx] = lanes[3][widx] = 0;
    uint32_t mask = (1u << w) - 1u;
    for (uint32_t i = 0; i < 32u; ++i) {
        for (unsigned l = 0; l < 4u; ++l) {
            uint32_t val = deltas[i * 4u + l] & mask;
            uint32_t bit = i * w;
            uint32_t word = bit >> 5;
            unsigned shift = bit & 31u;
            lanes[l][word] |= val << shift;
            if (shift + w > 32u) lanes[l][word + 1u] |= val >> (32u - shift);
        }
    }
    for (uint32_t widx = 0; widx < w; ++widx) {
        for (unsigned l = 0; l < 4u; ++l) {
            fx_put32(out, lanes[l][widx]);
            out += 4;
        }
    }
    return (size_t)(out - dst);
}

bool fx_encode_postings(fx_buf *out, const uint32_t *rows, uint32_t count, uint32_t *ref_out)
{
    if (out->n + 1u > (size_t)FX_REF_PAYLOAD) return false;
    *ref_out = (uint32_t)(out->n + 1u);

    uint32_t deltas[FX_FRAME_ROWS];
    uint8_t frame_buf[1u + 16u + 1u + 16u * 24u + 64u];

    /* Short posting fast path (2..127 rows): 1-byte header + StreamVByte! */
    if (count < FX_FRAME_ROWS) {
        uint32_t prev = 0;
        for (uint32_t i = 0; i < count; ++i) {
            deltas[i] = i == 0 ? rows[i] : (rows[i] - prev);
            prev = rows[i];
        }
        frame_buf[0] = (uint8_t)count;
        size_t body = encode_svb(frame_buf + 1u, deltas, count);
        return fx_buf_append(out, frame_buf, 1u + body);
    }

    /* Long posting (>= 128 rows): 0x80 marker + 16B skip header + BP128 / SVB tail. */
    uint32_t pos = 0, prev = 0;
    while (pos < count) {
        uint32_t rem = count - pos;
        uint32_t take = rem > FX_FRAME_ROWS ? FX_FRAME_ROWS : rem;
        for (uint32_t i = 0; i < take; ++i) {
            uint32_t r = rows[pos + i];
            deltas[i] = (pos + i == 0) ? r : (r - prev);
            prev = r;
        }
        size_t body = (take == FX_FRAME_ROWS)
                          ? encode_bp128(frame_buf + 17u, deltas)
                          : encode_svb(frame_buf + 17u, deltas, take);
        size_t total = 17u + body;
        uint32_t next_ref = 0;
        if (pos + take < count) {
            if (out->n + total + 1u > (size_t)FX_REF_PAYLOAD) return false;
            next_ref = (uint32_t)(out->n + total + 1u);
        }
        frame_buf[0] = 0x80u;
        fx_put32(frame_buf + 1u, rem);
        fx_put32(frame_buf + 5u, rows[pos + take - 1u]);
        fx_put32(frame_buf + 9u, pos == 0 ? 0u : rows[pos - 1u]);
        fx_put32(frame_buf + 13u, next_ref);
        if (!fx_buf_append(out, frame_buf, total)) return false;
        pos += take;
    }
    return true;
}

bool fx_read_frame_hdr(const uint8_t *postings, size_t post_len, uint32_t ref,
                       uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *frame_count)
{
    if (!ref || ref > FX_REF_PAYLOAD) return false;
    size_t off = (size_t)(ref - 1u);
    if (off >= post_len) return false;
    uint8_t tag = postings[off];
    if (tag >= 2u && tag < FX_FRAME_ROWS) {
        hdr->remaining = tag;
        hdr->last_row  = group_rows - 1u;
        hdr->prev_row  = 0u;
        hdr->next_ref  = 0u;
        hdr->is_short  = true;
        *frame_count   = tag;
        return true;
    }
    if (tag != 0x80u || post_len - off < 17u) return false;
    const uint8_t *p = postings + off + 1u;
    hdr->remaining = fx_u32(p + 0);
    hdr->last_row  = fx_u32(p + 4);
    hdr->prev_row  = fx_u32(p + 8);
    hdr->next_ref  = fx_u32(p + 12);
    hdr->is_short  = false;
    if (!hdr->remaining || hdr->remaining > group_rows || hdr->last_row >= group_rows) return false;
    uint32_t take = hdr->remaining > FX_FRAME_ROWS ? FX_FRAME_ROWS : hdr->remaining;
    if (hdr->remaining > FX_FRAME_ROWS) {
        if (!hdr->next_ref || hdr->next_ref <= ref || hdr->next_ref > FX_REF_PAYLOAD) return false;
    } else if (hdr->next_ref != 0u) {
        return false;
    }
    *frame_count = take;
    return true;
}

bool fx_decode_frame(const uint8_t *postings, size_t post_len, uint32_t ref,
                     uint32_t group_rows, fx_frame_hdr *hdr, uint32_t *out_rows,
                     uint32_t *out_count)
{
    uint32_t take = 0;
    if (!fx_read_frame_hdr(postings, post_len, ref, group_rows, hdr, &take)) return false;
    size_t off = (size_t)(ref - 1u) + (hdr->is_short ? 1u : 17u);
    const uint8_t *p = postings + off;
    const uint8_t *end = postings + post_len;
    bool is_first = (hdr->prev_row == 0u);
    uint32_t row = hdr->prev_row;

    if (!hdr->is_short && take == FX_FRAME_ROWS) {
        if (p >= end) return false;
        unsigned w = *p++;
        if (w < 1u || w > 24u || (size_t)(end - p) < (size_t)w * 16u) return false;
        uint32_t lanes[4][32];
        for (uint32_t widx = 0; widx < w; ++widx) {
            for (unsigned l = 0; l < 4u; ++l) { lanes[l][widx] = fx_u32(p); p += 4; }
        }
        uint32_t mask = (1u << w) - 1u;
        for (uint32_t i = 0; i < 32u; ++i) {
            uint32_t bit = i * w, word = bit >> 5;
            unsigned shift = bit & 31u;
            for (unsigned l = 0; l < 4u; ++l) {
                uint32_t d = (lanes[l][word] >> shift) & mask;
                if (shift + w > 32u) d |= (lanes[l][word + 1u] << (32u - shift)) & mask;
                uint32_t idx = i * 4u + l;
                if ((idx || !is_first) && !d) return false;
                if ((idx || !is_first) && d >= group_rows - row) return false;
                row = (idx == 0 && is_first) ? d : (row + d);
                if (row >= group_rows) return false;
                out_rows[idx] = row;
            }
        }
    } else {
        uint32_t ctrl_bytes = fx_ceil(take, 4u);
        if ((size_t)(end - p) < ctrl_bytes) return false;
        const uint8_t *ctrl = p;
        const uint8_t *data = p + ctrl_bytes;
        for (uint32_t i = 0; i < take; ++i) {
            unsigned len = ((ctrl[i >> 2] >> ((i & 3u) * 2u)) & 3u) + 1u;
            if ((size_t)(end - data) < len) return false;
            uint32_t d = 0;
            for (unsigned b = 0; b < len; ++b) d |= (uint32_t)data[b] << (8u * b);
            data += len;
            if ((i || !is_first) && !d) return false;
            row = (i == 0 && is_first) ? d : (row + d);
            if (row >= group_rows) return false;
            out_rows[i] = row;
        }
    }
    if (!hdr->is_short && out_rows[take - 1u] != hdr->last_row) return false;
    *out_count = take;
    return true;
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
        close(fd);
        return FIDX_CORRUPT;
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
