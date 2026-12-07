#include "v3.h"

#include <string.h>
#if FX_X86_AVX2
#include <immintrin.h>
#endif
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

size_t fx3_header_size(uint32_t groups, size_t column, size_t pipe)
{
    size_t size = FX_HEADER + column + 4 + pipe + (size_t)groups * FX3_ENTRY + FX_CRC;
    return (size + FX3_ALIGN - 1) & ~(size_t)(FX3_ALIGN - 1);
}

static uint32_t bucket_count(uint32_t distinct)
{
    uint32_t n = FX3_MIN_BUCKETS;
    while ((uint64_t)n * FX3_SLOTS * 85 < (uint64_t)distinct * 100) n *= 2;
    return n;
}

bool fx3_valid_layout(fx3_layout l, uint32_t rows, uint8_t version)
{
    if (!l.buckets || rows < FIDX_MIN_ROWS) return !l.buckets && !l.pages && !l.filters;
    return l.buckets >= FX3_MIN_BUCKETS && !(l.buckets & (l.buckets - 1)) &&
           l.buckets <= bucket_count(rows) && l.filters &&
           l.filters <= fx_ceil(rows, fx_compact(version) ? 24 : 16) &&
           l.pages <= fx_ceil(rows * 16, FX3_PAGE - 544);
}

uint32_t fx3_filter_index(uint64_t hash, uint32_t blocks)
{
    return (uint32_t)(((hash >> 32) * blocks) >> 32);
}

uint32_t fx3_bucket_index(uint64_t hash, uint32_t buckets)
{
    return (uint32_t)hash & (buckets - 1);
}

uint16_t fx3_fingerprint(uint64_t hash)
{
    return (uint16_t)(hash >> 48);
}

static uint32_t bloom_bit(uint32_t key, unsigned lane)
{
    static const uint32_t salt[8] = {
        UINT32_C(0x47b6137b), UINT32_C(0x44974d91), UINT32_C(0x8824ad5b),
        UINT32_C(0xa2b7289d), UINT32_C(0x705495c7), UINT32_C(0x2df1424b),
        UINT32_C(0x9efc4947), UINT32_C(0x5c6bfb31)
    };
    return UINT32_C(1) << ((key * salt[lane]) >> 27);
}

bool fx3_filter_test(const uint8_t *p, uint64_t hash)
{
    for (unsigned lane = 0; lane < 8; ++lane)
        if (!(fx_u32(p + 4 * lane) & bloom_bit((uint32_t)hash, lane))) return false;
    return true;
}

static void filter_add(uint8_t *p, uint64_t hash)
{
    for (unsigned lane = 0; lane < 8; ++lane, p += 4)
        fx_put32(p, fx_u32(p) | bloom_bit((uint32_t)hash, lane));
}

#if FX_X86_AVX2
__attribute__((target("avx2")))
static unsigned matches_avx2(const uint8_t *p, uint16_t fp)
{
    __m256i key = _mm256_set1_epi16((short)fp);
    __m256i found = _mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i_u *)(const void *)p), key);
    /* One bit from each lane. The caller reads bit 2*slot. */
    return (unsigned)_mm256_movemask_epi8(found) & UINT32_C(0x55555555);
}
#endif

unsigned fx3_matches(const uint8_t *p, uint16_t fp)
{
#if FX_X86_AVX2
    if (fx_avx2()) return matches_avx2(p, fp);
#endif
    unsigned mask = 0;
    for (unsigned i = 0; i < FX3_SLOTS; ++i)
        if ((uint32_t)p[2 * i] + ((uint32_t)p[2 * i + 1] << 8) == fp) mask |= 1u << (2 * i);
    return mask;
}

uint32_t fx3_unit_crc(uint32_t identity, uint32_t group, uint32_t index,
                      const uint8_t *p, size_t unit)
{
    uint8_t domain[12];
    fx_put32(domain, (uint32_t)unit);
    fx_put32(domain + 4, group);
    fx_put32(domain + 8, index);
    return fx_crc32c(fx_crc32c(identity, domain, sizeof(domain)), p, unit - FX_CRC);
}

static size_t tail_size(uint32_t count, size_t width)
{
    return count ? (count * width + FX_CRC + FX3_ALIGN - 1) & ~(size_t)(FX3_ALIGN - 1) : 0;
}

size_t fx_tier_size(uint8_t version, fx_tier tier, uint32_t count)
{
    return fx_tier_size_ex(version, 0, tier, count);
}

size_t fx_tier_size_ex(uint8_t version, uint16_t flags, fx_tier tier, uint32_t count)
{
    if (version == FX_V6 && (flags & (tier == FX_FILTER ? FX_DENSE_FILTER : FX_DENSE_DIRECTORY)))
        return (size_t)count * (tier == FX_FILTER ? FX4_FILTER : FX4_BUCKET);
    if (!fx_compact(version)) return (size_t)count * (tier == FX_FILTER ? FX3_FILTER : FX3_BUCKET);
    uint32_t capacity = tier == FX_FILTER ? FX4_FILTERS : FX4_BUCKETS;
    size_t width = tier == FX_FILTER ? FX4_FILTER : FX4_BUCKET;
    return (size_t)(count / capacity) * FX3_PAGE + tail_size(count % capacity, width);
}

fx_unit fx_tier_unit(uint8_t version, fx_tier tier, uint32_t count, uint32_t record)
{
    return fx_tier_unit_ex(version, 0, tier, count, record);
}

fx_unit fx_tier_unit_ex(uint8_t version, uint16_t flags, fx_tier tier, uint32_t count, uint32_t record)
{
    if (version == FX_V6 && (flags & (tier == FX_FILTER ? FX_DENSE_FILTER : FX_DENSE_DIRECTORY))) {
        size_t width = tier == FX_FILTER ? FX4_FILTER : FX4_BUCKET;
        return (fx_unit){(size_t)record * width, width, 0, record};
    }
    if (!fx_compact(version)) {
        size_t width = tier == FX_FILTER ? FX3_FILTER : FX3_BUCKET;
        return (fx_unit){record * width, width, 0, record};
    }
    uint32_t capacity = tier == FX_FILTER ? FX4_FILTERS : FX4_BUCKETS;
    size_t width = tier == FX_FILTER ? FX4_FILTER : FX4_BUCKET;
    uint32_t page = record / capacity;
    size_t size = page == count / capacity ? tail_size(count % capacity, width) : FX3_PAGE;
    return (fx_unit){(size_t)page * FX3_PAGE, size, (record % capacity) * width, page};
}

uint32_t fx_tier_crc(uint8_t version, fx_tier tier, uint32_t identity, uint32_t group,
                     uint32_t index, const uint8_t *p, size_t unit)
{
    if (version == FX_V4)
        identity = fx_crc32c(identity, (const uint8_t *)(tier == FX_FILTER ? "FILT" : "DIRS"), 4);
    return fx3_unit_crc(identity, group, index, p, unit);
}

static void radix_pairs(fx3_pair *pairs, fx3_pair *scratch, uint32_t count, unsigned shift)
{
    if (count <= 24) {
        for (uint32_t i = 1; i < count; ++i) {
            fx3_pair pair = pairs[i];
            uint32_t j = i;
            while (j && pairs[j - 1].hash > pair.hash) {
                pairs[j] = pairs[j - 1];
                --j;
            }
            pairs[j] = pair;
        }
        return;
    }
    /* Histogram, then stable scatter on one high digit. Refine only
     * oversized buckets; common duplicate keys need no scatter at all. */
    uint32_t end[256] = {0}, cursor[256], total = 0;
    uint64_t different = 0, first = pairs[0].hash;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t h = pairs[i].hash;
        different |= h ^ first;
        ++end[(h >> shift) & 255];
    }
    if (!different) return;
    if (end[(first >> shift) & 255] == count) {
        radix_pairs(pairs, scratch, count, shift - 8);
        return;
    }
    for (unsigned i = 0; i < 256; ++i) {
        cursor[i] = total;
        total += end[i];
        end[i] = total;
    }
    for (uint32_t i = 0; i < count; ++i)
        scratch[cursor[(pairs[i].hash >> shift) & 255]++] = pairs[i];
    memcpy(pairs, scratch, (size_t)count * sizeof(*pairs));
    if (shift)
        for (uint32_t begin = 0, i = 0; i < 256; begin = end[i++])
            if (end[i] - begin > 1)
                radix_pairs(pairs + begin, scratch + begin, end[i] - begin, shift - 8);
}

void fx3_sort_pairs(fx3_pair *pairs, fx3_pair *scratch, uint32_t count)
{
    radix_pairs(pairs, scratch, count, 56);
}

static uint32_t run_end(const fx3_pair *pairs, uint32_t end, uint32_t first)
{
    uint32_t i = first + 1;
    while (i < end && pairs[i].hash == pairs[first].hash) ++i;
    return i;
}

static size_t stream_encode(uint8_t *p, const uint32_t *delta, uint32_t count)
{
    uint32_t keys = fx_ceil(count, 4);
    memset(p, 0, keys);
    uint8_t *out = p + keys;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t v = delta[i];
        unsigned width = 0;
        do {
            *out++ = (uint8_t)v;
            v >>= 8;
            ++width;
        } while (v);
        p[i / 4] |= (uint8_t)((width - 1) << (2 * (i % 4)));
    }
    return (size_t)(out - p);
}

/* Four vertical lanes; each vector holds the next 32 bits of each lane.
 * The byte order is the same on vector and scalar implementations. */
static size_t bp_encode(uint8_t *p, const uint32_t delta[FX3_BLOCK], uint32_t largest)
{
    unsigned width = 0;
    while (largest) {
        ++width;
        largest >>= 1;
    }
    p[0] = (uint8_t)width;
    uint32_t words[24][4] = {{0}};
    for (unsigned i = 0; i < 32; ++i) {
        unsigned bit = i * width, word = bit / 32, shift = bit % 32;
        for (unsigned lane = 0; lane < 4; ++lane) {
            uint32_t d = delta[4 * i + lane];
            words[word][lane] |= d << shift;
            if (shift + width > 32) words[word + 1][lane] |= d >> (32 - shift);
        }
    }
    for (unsigned i = 0; i < width; ++i)
        for (unsigned lane = 0; lane < 4; ++lane)
            fx_put32(p + 1 + 16 * i + 4 * lane, words[i][lane]);
    return 1 + 16 * width;
}

static bool list_encode(fx_buf *pages, const fx3_pair *pairs, uint32_t count, uint32_t *ref)
{
    uint32_t base = 0;
    size_t previous_frame = 0;
    for (uint32_t i = 0; i < count;) {
        uint32_t remaining = count - i, n = remaining < FX3_BLOCK ? remaining : FX3_BLOCK;
        uint32_t delta[FX3_BLOCK], row = base, largest = 0;
        for (uint32_t j = 0; j < n; ++j) {
            uint32_t next = pairs[i + j].row;
            delta[j] = next - row;
            if (delta[j] > largest) largest = delta[j];
            row = next;
        }
        uint8_t record[FX3_FRAME + 4 * FX3_BLOCK + FX3_BLOCK / 4];
        size_t bytes = FX3_FRAME + (n == FX3_BLOCK ?
            bp_encode(record + FX3_FRAME, delta, largest) :
            stream_encode(record + FX3_FRAME, delta, n));
        size_t start = pages->n >= FX3_PAGE ? pages->n - FX3_PAGE : 0;
        uint32_t used = pages->n ? fx_u32(pages->p + start) : FX3_PAGE;
        if (used + bytes > FX3_PAGE - FX_CRC) {
            start = pages->n;
            if (!fx_grow(pages, FX3_PAGE)) return false;
            memset(pages->p + start, 0, FX3_PAGE);
            pages->n += FX3_PAGE;
            used = 4;
        }
        size_t at = start + used;
        if (at >= FX3_INLINE) return false;
        if (!i) *ref = (uint32_t)at;
        else fx_put32(pages->p + previous_frame + 12, (uint32_t)at);
        fx_put32(record, remaining);
        fx_put32(record + 4, row);
        fx_put32(record + 8, base);
        fx_put32(record + 12, 0);
        memcpy(pages->p + at, record, bytes);
        fx_put32(pages->p + start, used + (uint32_t)bytes);
        previous_frame = at;
        base = row;
        i += n;
    }
    return true;
}

static void seal(fx_buf *buf, size_t unit, uint32_t identity, uint32_t group)
{
    for (size_t at = 0; at < buf->n; at += unit) {
        uint8_t *p = buf->p + at;
        fx_put32(p + unit - FX_CRC, fx3_unit_crc(identity, group, (uint32_t)(at / unit), p, unit));
    }
}

static void seal_tier(fx_buf *buf, uint8_t version, fx_tier tier, uint32_t count,
                      uint32_t identity, uint32_t group)
{
    uint32_t step = version == FX_V4 ? (tier == FX_FILTER ? FX4_FILTERS : FX4_BUCKETS) : 1;
    for (uint32_t i = 0; i < count; i += step) {
        fx_unit u = fx_tier_unit(version, tier, count, i);
        uint8_t *p = buf->p + u.offset;
        fx_put32(p + u.size - FX_CRC,
                 fx_tier_crc(version, tier, identity, group, u.index, p, u.size));
    }
}

bool fx3_encode(const fx3_pair *pairs, uint32_t count, uint32_t identity, uint32_t group,
                uint8_t version, uint16_t flags,
                fx_buf *directory, fx_buf *pages, fx_buf *filters,
                fx3_layout *layout, fidx_group_stats *stats)
{
    *stats = (fidx_group_stats){0};
    *layout = (fx3_layout){0};
    directory->n = pages->n = filters->n = 0;
    if (!count) return true;
    uint32_t distinct = 0;
    for (uint32_t i = 0; i < count; i = run_end(pairs, count, i)) ++distinct;
    uint32_t buckets = bucket_count(distinct), blocks = fx_ceil(distinct, fx_compact(version) ? 24 : 16);
    size_t dir_size = fx_tier_size_ex(version, flags, FX_DIRECTORY, buckets);
    size_t filter_size = fx_tier_size_ex(version, flags, FX_FILTER, blocks);
    if (!fx_grow(directory, dir_size) || !fx_grow(filters, filter_size)) return false;
    memset(directory->p, 0, directory->n = dir_size);
    memset(filters->p, 0, filters->n = filter_size);
    for (uint32_t i = 0; i < count;) {
        uint32_t end = run_end(pairs, count, i), length = end - i, ref;
        if (length == 1) ref = FX3_INLINE | pairs[i].row;
        else if (!list_encode(pages, pairs + i, length, &ref)) return false;
        if (length > stats->largest_slot) stats->largest_slot = length;
        uint64_t hash = pairs[i].hash;
        fx_unit filter = fx_tier_unit_ex(version, flags, FX_FILTER, blocks, fx3_filter_index(hash, blocks));
        filter_add(filters->p + filter.offset + filter.record, hash);
        uint32_t bucket = fx3_bucket_index(hash, buckets);
        bool inserted = false;
        do {
            fx_unit dir = fx_tier_unit_ex(version, flags, FX_DIRECTORY, buckets, bucket);
            uint8_t *p = directory->p + dir.offset + dir.record;
            for (unsigned slot = 0; slot < FX3_SLOTS; ++slot) {
                uint8_t *value = p + 2 * FX3_SLOTS + 4 * slot;
                if (fx_u32(value)) continue;
                uint16_t fp = fx3_fingerprint(hash);
                p[2 * slot] = (uint8_t)fp;
                p[2 * slot + 1] = (uint8_t)(fp >> 8);
                fx_put32(value, ref);
                inserted = true;
                break;
            }
            bucket = (bucket + 1) & (buckets - 1);
        } while (!inserted);
        i = end;
    }
    stats->occupied_slots = distinct;
    if (!fx_sealed(version)) {
        seal_tier(filters, version, FX_FILTER, blocks, identity, group);
        seal_tier(directory, version, FX_DIRECTORY, buckets, identity, group);
        seal(pages, FX3_PAGE, identity, group);
    }
    *layout = (fx3_layout){buckets, (uint32_t)(pages->n / FX3_PAGE), blocks};
    return true;
}

bool fx3_parse_frame(const uint8_t page[FX3_PAGE], uint32_t offset,
                     uint32_t rows, uint32_t ref, fx3_frame *f)
{
    uint32_t used = fx_u32(page);
    if (used > FX3_PAGE - FX_CRC || offset < 4 || offset > used ||
        used - offset <= FX3_FRAME) return false;
    const uint8_t *p = page + offset;
    *f = (fx3_frame){fx_u32(p), fx_u32(p + 4), fx_u32(p + 8), fx_u32(p + 12),
                     p + FX3_FRAME, page + used};
    return f->remaining && f->remaining <= rows && f->base <= f->last && f->last < rows &&
           (f->remaining > FX3_BLOCK ? f->next > ref : !f->next);
}

static bool stream_decode(const uint8_t *p, const uint8_t *end, uint32_t *delta, uint32_t count)
{
    uint32_t keys = fx_ceil(count, 4);
    if ((size_t)(end - p) < keys) return false;
    const uint8_t *in = p + keys;
    for (uint32_t i = 0; i < count; ++i) {
        unsigned width = 1 + (((unsigned)p[i / 4] >> (2 * (i % 4))) & 3);
        if ((size_t)(end - in) < width || (width > 1 && !in[width - 1])) return false;
        uint32_t v = 0;
        for (unsigned j = 0; j < width; ++j) v |= (uint32_t)*in++ << (8 * j);
        delta[i] = v;
    }
    return true;
}

static bool bp_decode(const uint8_t *p, const uint8_t *end, uint32_t *delta)
{
    unsigned width = *p++;
    if (!width || width > 24 || (size_t)(end - p) < 16 * width) return false;
    uint32_t mask = (UINT32_C(1) << width) - 1;
    for (unsigned i = 0; i < 32; ++i) {
        unsigned bit = i * width, shift = bit % 32;
        const uint8_t *word = p + 16 * (bit / 32);
#if defined(__SSE2__)
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)word);
        v = _mm_srl_epi32(v, _mm_cvtsi32_si128((int)shift));
        if (shift + width > 32) {
            __m128i hi = _mm_loadu_si128((const __m128i *)(const void *)(word + 16));
            v = _mm_or_si128(v, _mm_sll_epi32(hi, _mm_cvtsi32_si128((int)(32 - shift))));
        }
        _mm_storeu_si128((__m128i *)(void *)(delta + 4 * i),
                         _mm_and_si128(v, _mm_set1_epi32((int)mask)));
#else
        for (unsigned lane = 0; lane < 4; ++lane) {
            uint32_t v = fx_u32(word + lane * 4) >> shift;
            if (shift + width > 32) v |= fx_u32(word + 16 + lane * 4) << (32 - shift);
            delta[4 * i + lane] = v & mask;
        }
#endif
    }
    return true;
}

bool fx3_decode_frame(fx3_frame f, uint32_t rows, uint32_t ids[FX3_BLOCK])
{
    uint32_t n = f.remaining < FX3_BLOCK ? f.remaining : FX3_BLOCK;
    if (!(n == FX3_BLOCK ? bp_decode(f.data, f.end, ids) : stream_decode(f.data, f.end, ids, n)))
        return false;
    uint32_t row = f.base;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t d = ids[i];
        if ((i && !d) || d >= rows - row) return false;
        ids[i] = row += d;
    }
    return row == f.last;
}
