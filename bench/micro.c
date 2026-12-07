#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef FIDX_WITH_CROARING
#include <roaring/roaring.h>
#endif

#if defined(__GNUC__) || defined(__clang__)
#define NOINLINE __attribute__((noinline))
#else
#define NOINLINE
#endif

#define DIGEST_INIT UINT64_C(14695981039346656037)
#define MAX_REPEATS 31

enum { MOD = 1, RANK = 2, OFFSET = 4, ALL = MOD | RANK | OFFSET };

struct options {
    uint64_t rows, seed, from, to, hashes;
    size_t queries, repeats;
    int suite;
    bool timed;
};

static void die(const char *message)
{
    fprintf(stderr, "fidx-micro: %s\n", message);
    exit(EXIT_FAILURE);
}

static void *array_alloc(size_t count, size_t size)
{
    if (count > SIZE_MAX / size)
        die("allocation size overflow");
    void *p = calloc(count ? count : 1, size);
    if (!p)
        die("allocation failed");
    return p;
}

static void expect(const char *what, uint64_t key, uint64_t got, uint64_t want)
{
    if (got != want) {
        fprintf(stderr, "%s at %" PRIu64 ": got %" PRIu64 ", expected %" PRIu64 "\n",
                what, key, got, want);
        exit(EXIT_FAILURE);
    }
}

static uint64_t digest_add(uint64_t digest, uint64_t value)
{
    return (digest ^ value) * UINT64_C(1099511628211);
}

static uint64_t random64(uint64_t *state)
{
    uint64_t z = (*state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static uint64_t slot_count(uint64_t rows)
{
    const uint64_t extra = rows / 10;
    if (!rows || rows > UINT64_MAX - extra - 7)
        die("rows cannot produce a nonzero, 8-aligned uint64_t slot count");
    return (rows + extra + 7) & ~UINT64_C(7);
}

static uint64_t reciprocal(uint64_t d)
{
    // floor(2^64 / d) without needing to represent 2^64; d >= 8.
    return UINT64_MAX / d + (UINT64_MAX % d == d - 1);
}

static uint64_t mulhi(uint64_t x, uint64_t y)
{
#if defined(__SIZEOF_INT128__) && !defined(FIDX_PORTABLE_MULHI)
    __extension__ typedef unsigned __int128 uint128_t;
    return (uint64_t)(((uint128_t)x * y) >> 64);
#else
    const uint64_t xl = (uint32_t)x, xh = x >> 32;
    const uint64_t yl = (uint32_t)y, yh = y >> 32;
    const uint64_t a = xl * yl, b = xh * yl + (a >> 32);
    const uint64_t c = xl * yh + (uint32_t)b;
    return xh * yh + (b >> 32) + (c >> 32);
#endif
}

static uint64_t exact_mod(uint64_t hash, uint64_t d, uint64_t m)
{
    // The floor reciprocal underestimates the true quotient by at most one.
    const uint64_t r = hash - mulhi(hash, m) * d;
    return r >= d ? r - d : r;
}

struct mod_context {
    uint64_t d, m;
};

static NOINLINE uint64_t direct_batch(const void *context, const void *input, size_t n)
{
    const struct mod_context *c = context;
    const uint64_t *keys = input;
    const uint64_t d = c->d;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i)
        sum += keys[i] % d;
    return sum;
}

static NOINLINE uint64_t reciprocal_batch(const void *context, const void *input, size_t n)
{
    const struct mod_context *c = context;
    const uint64_t *keys = input;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i)
        sum += exact_mod(keys[i], c->d, c->m);
    return sum;
}

typedef uint64_t (*batch_fn)(const void *, const void *, size_t);

struct method {
    const char *name;
    batch_fn batch;
    const void *context;
    uint64_t bytes;
};

struct result {
    uint64_t digest, sum;
};

static void record(struct result *result, uint64_t value)
{
    result->digest = digest_add(result->digest, value);
    result->sum += value;
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        die("clock_gettime(CLOCK_MONOTONIC) failed");
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static int compare_ns(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static void compare_batches(const struct options *o, const char *suite, const char *dataset,
                            const char *pattern, const void *query, struct result expected,
                            const struct method *methods, size_t count)
{
    uint64_t samples[5][MAX_REPEATS];
    for (size_t m = 0; m < count; ++m) {
        const struct method *p = &methods[m];
        expect(p->name, 0, p->batch(p->context, query, o->queries), expected.sum);
    }
    if (o->timed) {
        for (size_t rep = 0; rep < o->repeats; ++rep) {
            for (size_t i = 0; i < count; ++i) {
                const size_t m = (i + rep) % count;
                const struct method *p = &methods[m];
                const uint64_t start = now_ns();
                const uint64_t sum = p->batch(p->context, query, o->queries);
                const uint64_t end = now_ns();
                samples[m][rep] = end - start;
                expect(p->name, rep, sum, expected.sum);
            }
        }
    }
    for (size_t m = 0; m < count; ++m) {
        printf("%s\t%s\t%s\t%s\t%zu\t%" PRIu64 "\t%016" PRIx64,
               suite, dataset, pattern, methods[m].name, o->queries, methods[m].bytes,
               expected.digest);
        if (o->timed) {
            uint64_t sorted[MAX_REPEATS];
            memcpy(sorted, samples[m], o->repeats * sizeof(*sorted));
            qsort(sorted, o->repeats, sizeof(*sorted), compare_ns);
            const double median = (double)sorted[o->repeats / 2]
                                + (double)sorted[(o->repeats - 1) / 2];
            printf("\t%.3f\t%.3f\t", (double)sorted[0] / (double)o->queries,
                   median / (2.0 * (double)o->queries));
            for (size_t r = 0; r < o->repeats; ++r)
                printf("%s%" PRIu64, r ? "," : "", samples[m][r]);
        }
        putchar('\n');
    }
}

struct mod_check {
    uint64_t divisors, pairs, corrected, digest;
};

static void check_hash(struct mod_check *check, uint64_t h, uint64_t d, uint64_t m)
{
    const uint64_t expected = h % d;
    const uint64_t actual = exact_mod(h, d, m);
    if (actual != expected)
        fprintf(stderr, "modulo divisor=%" PRIu64 "\n", d);
    expect("exact modulo", h, actual, expected);
    check->corrected += h - mulhi(h, m) * d >= d;
    check->digest = digest_add(check->digest, actual);
    ++check->pairs;
}

static void check_divisor(struct mod_check *check, uint64_t d, uint64_t *seed, uint64_t hashes)
{
    static const uint64_t edges[] = {
        0, 1, 7, 8, 9, UINT32_MAX - 1, UINT32_MAX, UINT64_C(1) << 32,
        (UINT64_C(1) << 63) - 1, UINT64_C(1) << 63, (UINT64_C(1) << 63) + 1,
        UINT64_MAX - 8, UINT64_MAX - 1, UINT64_MAX
    };
    const uint64_t m = reciprocal(d), last_q = UINT64_MAX / d;
    const uint64_t quotients[] = {1, last_q >= 2 ? 2 : 1, last_q / 2, last_q,
                                 random64(seed) % last_q + 1};
    check->digest = digest_add(check->digest, d);
    ++check->divisors;
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i)
        check_hash(check, edges[i], d, m);
    for (size_t i = 0; i < sizeof(quotients) / sizeof(quotients[0]); ++i) {
        const uint64_t multiple = quotients[i] * d;
        if (multiple)
            check_hash(check, multiple - 1, d, m);
        check_hash(check, multiple, d, m);
        check_hash(check, multiple + 1, d, m); // An aligned multiple is not UINT64_MAX.
    }
    for (uint64_t i = 0; i < hashes; ++i)
        check_hash(check, random64(seed), d, m);
}

static void run_mod(const struct options *o, uint64_t slots)
{
    uint64_t seed = o->seed;
    const uint64_t first = slot_count(o->from), last = slot_count(o->to);
    struct mod_check sweep = {.digest = DIGEST_INIT}, edges = {.digest = DIGEST_INIT};
    for (uint64_t d = first;; d += 8) {
        check_divisor(&sweep, d, &seed, o->hashes);
        if (d == last)
            break;
    }
    expect("slot_count(7)", 7, slot_count(7), 8);
    expect("slot_count(8)", 8, slot_count(8), 8);
    expect("slot_count(9)", 9, slot_count(9), 16);
    expect("slot_count(22)", 22, slot_count(22), 24);
    expect("slot_count(23)", 23, slot_count(23), 32);
    check_divisor(&edges, slots, &seed, o->hashes);
    for (uint64_t p = 8;; p <<= 1) {
        if (p >= 16)
            check_divisor(&edges, p - 8, &seed, o->hashes);
        check_divisor(&edges, p, &seed, o->hashes);
        check_divisor(&edges, p + 8, &seed, o->hashes);
        if (p == (UINT64_C(1) << 63))
            break;
    }
    check_divisor(&edges, UINT64_MAX - 7, &seed, o->hashes);
    if (sweep.corrected == 0 && edges.corrected == 0)
        die("correction branch not covered");
    printf("# mod sweep_rows=%" PRIu64 "..%" PRIu64 " divisors=%" PRIu64
           "..%" PRIu64 " count=%" PRIu64 " pairs=%" PRIu64 " corrected=%" PRIu64
           " digest=%016" PRIx64 " edge_cases=%" PRIu64 " edge_pairs=%" PRIu64
           " edge_corrected=%" PRIu64 " edge_digest=%016" PRIx64 "\n",
           o->from, o->to, first, last, sweep.divisors, sweep.pairs, sweep.corrected,
           sweep.digest, edges.divisors, edges.pairs, edges.corrected, edges.digest);
    uint64_t *keys = array_alloc(o->queries, sizeof(*keys));
    const struct mod_context c = {slots, reciprocal(slots)};
    struct result expected = {DIGEST_INIT, 0};
    seed = o->seed;
    for (size_t i = 0; i < o->queries; ++i) {
        keys[i] = random64(&seed);
        const uint64_t want = keys[i] % slots;
        expect("modulo query", i, exact_mod(keys[i], slots, c.m), want);
        record(&expected, want);
    }
    const struct method methods[] = {
        {"uint64_mod", direct_batch, &c, 0},
        {"reciprocal_corrected", reciprocal_batch, &c, 0}
    };
    compare_batches(o, "mod", "fidx", "random_u64", keys, expected, methods, 2);
    free(keys);
}

enum { RANK_WORDS_PER_CHECKPOINT = 8 };

struct bitmap {
    uint64_t *words;
    uint32_t *prefix;
    size_t nwords, ncheck;
};

static unsigned pop64(uint64_t x)
{
#if defined(__GNUC__) || defined(__clang__)
    return (unsigned)__builtin_popcountll(x);
#else
    x -= (x >> 1) & UINT64_C(0x5555555555555555);
    x = (x & UINT64_C(0x3333333333333333)) + ((x >> 2) & UINT64_C(0x3333333333333333));
    x = (x + (x >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
    return (unsigned)((x * UINT64_C(0x0101010101010101)) >> 56);
#endif
}

static struct bitmap bitmap_build(uint32_t slots, const uint32_t *positions, uint32_t n)
{
    struct bitmap b = {0};
    b.nwords = (size_t)(((uint64_t)slots + 63) / 64);
    b.ncheck = (b.nwords + RANK_WORDS_PER_CHECKPOINT - 1) / RANK_WORDS_PER_CHECKPOINT;
    b.words = array_alloc(b.nwords, sizeof(*b.words));
    b.prefix = array_alloc(b.ncheck, sizeof(*b.prefix));
    for (uint32_t i = 0; i < n; ++i)
        b.words[positions[i] / 64] |= UINT64_C(1) << (positions[i] % 64);
    uint32_t prefix = 0;
    for (size_t w = 0; w < b.nwords; ++w) {
        if (w % RANK_WORDS_PER_CHECKPOINT == 0)
            b.prefix[w / RANK_WORDS_PER_CHECKPOINT] = prefix;
        prefix += pop64(b.words[w]);
    }
    expect("bitmap cardinality", slots, prefix, n);
    return b;
}

static uint32_t bitmap_rank(const struct bitmap *b, uint32_t key)
{
    const size_t word = key / 64, block = word / RANK_WORDS_PER_CHECKPOINT;
    uint32_t rank = b->prefix[block];
    for (size_t w = block * RANK_WORDS_PER_CHECKPOINT; w < word; ++w)
        rank += pop64(b->words[w]);
    return rank + pop64(b->words[word] & (UINT64_MAX >> (63 - key % 64)));
}

static NOINLINE uint64_t bitmap_batch(const void *context, const void *input, size_t n)
{
    const uint32_t *keys = input;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i)
        sum += bitmap_rank(context, keys[i]);
    return sum;
}

#ifdef FIDX_WITH_CROARING
static NOINLINE uint64_t roaring_batch(const void *context, const void *input, size_t n)
{
    const uint32_t *keys = input;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i)
        sum += roaring_bitmap_rank(context, keys[i]);
    return sum;
}
#endif

enum pattern { RANDOM, SEQUENTIAL, HOT, PATTERN_COUNT };
static const char *const pattern_names[] = {"random", "sequential", "hot90"};

struct hot_window {
    uint32_t first, count;
};

static struct hot_window centered_window(uint32_t limit, uint32_t center)
{
    const uint32_t count = limit < 256 ? limit : 256;
    const uint32_t first = center > count / 2 ? center - count / 2 : 0;
    return (struct hot_window){first < limit - count ? first : limit - count, count};
}

static uint32_t lower_bound(const uint32_t *positions, uint32_t n, uint32_t key)
{
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (positions[mid] < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static void fill_queries(uint32_t *query, size_t n, uint32_t limit,
                         enum pattern pattern, uint64_t seed, struct hot_window hot)
{
    uint32_t next = (uint32_t)(random64(&seed) % limit);
    for (size_t i = 0; i < n; ++i) {
        if (pattern == SEQUENTIAL) {
            query[i] = next;
            if (++next == limit)
                next = 0;
        } else if (pattern == HOT && random64(&seed) % 10 < 9) {
            query[i] = hot.first + (uint32_t)(random64(&seed) % hot.count);
        } else {
            query[i] = (uint32_t)(random64(&seed) % limit);
        }
    }
}

static void run_rank(const struct options *o, const char *dataset, uint32_t slots,
                     const uint32_t *positions, uint32_t occupied)
{
    const struct bitmap b = bitmap_build(slots, positions, occupied);
    struct method methods[2] = {
        {"bitmap_rank512", bitmap_batch, &b,
         (uint64_t)b.nwords * sizeof(*b.words) + (uint64_t)b.ncheck * sizeof(*b.prefix)}
    };
    size_t count = 1;
#ifdef FIDX_WITH_CROARING
    roaring_bitmap_t *built = roaring_bitmap_of_ptr(occupied, positions);
    if (!built)
        die("roaring_bitmap_of_ptr failed");
    roaring_bitmap_run_optimize(built);
    const size_t bytes = roaring_bitmap_portable_size_in_bytes(built);
    char *serialized = array_alloc(bytes, 1);
    expect("CRoaring serialized length", slots, roaring_bitmap_portable_serialize(built, serialized),
           bytes);
    roaring_bitmap_t *r = roaring_bitmap_portable_deserialize_safe(serialized, bytes);
    if (!r || !roaring_bitmap_equals(built, r))
        die("CRoaring portable round trip failed");
    roaring_bitmap_free(built);
    free(serialized);
    methods[count++] = (struct method){"croaring_rank", roaring_batch, r, bytes};
#endif
    // A sorted-position scan is independent of both rank implementations.
    uint32_t *oracle = array_alloc(slots, sizeof(*oracle));
    uint32_t prefix = 0;
    for (uint32_t key = 0; key < slots; ++key) {
        if (prefix < occupied && positions[prefix] == key)
            ++prefix;
        oracle[key] = prefix;
        expect("plain bitmap rank", key, bitmap_rank(&b, key), prefix);
#ifdef FIDX_WITH_CROARING
        expect("CRoaring rank", key, roaring_bitmap_rank(r, key), prefix);
#endif
    }
    expect("rank oracle cardinality", slots, prefix, occupied);
    if (o) {
        const struct hot_window hot = centered_window(slots, slots / 2);
        uint32_t *query = array_alloc(o->queries, sizeof(*query));
        for (enum pattern p = RANDOM; p < PATTERN_COUNT; ++p) {
            struct result expected = {DIGEST_INIT, 0};
            fill_queries(query, o->queries, slots, p, o->seed, hot);
            for (size_t i = 0; i < o->queries; ++i)
                record(&expected, oracle[query[i]]);
            compare_batches(o, "rank", dataset, pattern_names[p], query, expected, methods, count);
        }
        free(query);
    }
    free(oracle);
#ifdef FIDX_WITH_CROARING
    roaring_bitmap_free(r);
#endif
    free(b.prefix);
    free(b.words);
}

struct checkpoint {
    uint64_t absolute, byte_index;
};

struct offset_index {
    const uint8_t *stream;
    const struct checkpoint *checkpoints;
};

static uint8_t *write_delta(uint8_t *p, uint64_t delta)
{
    while (delta >= 128) {
        *p++ = (uint8_t)((delta & 127) | 128);
        delta >>= 7;
    }
    *p++ = (uint8_t)delta;
    return p;
}

static uint64_t read_delta(const uint8_t **next)
{
    // Only reads the in-process encoder's canonical input (not an external parser).
    const uint8_t *p = *next;
    uint64_t value = 0;
    unsigned shift = 0;
    uint8_t byte;
    do {
        byte = *p++;
        value |= (uint64_t)(byte & 127) << shift;
        shift += 7;
    } while (byte & 128);
    *next = p;
    return value;
}

#define OFFSET_KERNEL(stride)                                                                    \
    static uint64_t offset_##stride(const struct offset_index *index, uint32_t ordinal)           \
    {                                                                                             \
        const struct checkpoint *c = &index->checkpoints[ordinal / (stride)];                      \
        const uint8_t *p = index->stream + c->byte_index;                                          \
        uint64_t absolute = c->absolute;                                                           \
        for (unsigned i = 0; i < ordinal % (stride); ++i)                                          \
            absolute += read_delta(&p);                                                           \
        return absolute;                                                                          \
    }                                                                                             \
    static NOINLINE uint64_t offset_batch_##stride(const void *context, const void *input, size_t n) \
    {                                                                                             \
        const uint32_t *keys = input;                                                              \
        uint64_t sum = 0;                                                                          \
        for (size_t i = 0; i < n; ++i)                                                             \
            sum += offset_##stride(context, keys[i]);                                             \
        return sum;                                                                               \
    }

OFFSET_KERNEL(16)
OFFSET_KERNEL(32)
OFFSET_KERNEL(64)
OFFSET_KERNEL(128)

static NOINLINE uint64_t direct_offset_batch(const void *context, const void *input, size_t n)
{
    const uint64_t *absolute = context;
    const uint32_t *keys = input;
    uint64_t sum = 0;
    for (size_t i = 0; i < n; ++i)
        sum += absolute[keys[i]];
    return sum;
}

static void run_offsets(const struct options *o, const char *dataset, const uint64_t *absolute,
                        uint32_t n, struct hot_window hot)
{
    static const struct {
        unsigned stride;
        const char *name;
        batch_fn batch;
        uint64_t (*lookup)(const struct offset_index *, uint32_t);
    } variants[] = {
        {16, "leb128_stride16", offset_batch_16, offset_16},
        {32, "leb128_stride32", offset_batch_32, offset_32},
        {64, "leb128_stride64", offset_batch_64, offset_64},
        {128, "leb128_stride128", offset_batch_128, offset_128}
    };
    if (!n)
        return;
    uint64_t stream_bytes = 0;
    for (uint32_t i = 1; i < n; ++i) {
        if (absolute[i] < absolute[i - 1])
            die("offsets must be nondecreasing");
        uint64_t delta = absolute[i] - absolute[i - 1];
        do {
            ++stream_bytes;
            delta >>= 7;
        } while (delta);
    }
    if (stream_bytes > PTRDIFF_MAX)
        die("offset stream too large");
    uint8_t *stream = array_alloc((size_t)stream_bytes, 1), *next = stream;
    struct checkpoint *checkpoints[4];
    struct offset_index indexes[4];
    struct method methods[5] = {{"absolute_u64", direct_offset_batch, absolute, (uint64_t)n * 8}};
    for (size_t v = 0; v < 4; ++v) {
        const uint64_t count = ((uint64_t)n + variants[v].stride - 1) / variants[v].stride;
        checkpoints[v] = array_alloc((size_t)count, sizeof(*checkpoints[v]));
        indexes[v] = (struct offset_index){stream, checkpoints[v]};
        methods[v + 1] = (struct method){
            variants[v].name, variants[v].batch, &indexes[v], stream_bytes + count * 16
        };
    }
    for (uint32_t i = 0; i < n; ++i) {
        for (size_t v = 0; v < 4; ++v) {
            const unsigned stride = variants[v].stride;
            if (i % stride == 0)
                checkpoints[v][i / stride] = (struct checkpoint){absolute[i], (uint64_t)(next - stream)};
        }
        if (i < n - 1)
            next = write_delta(next, absolute[i + 1] - absolute[i]);
    }
    expect("encoded offset bytes", n, (uint64_t)(next - stream), stream_bytes);
    for (size_t v = 0; v < 4; ++v) {
        for (uint32_t i = 0; i < n; ++i)
            expect(variants[v].name, i, variants[v].lookup(&indexes[v], i), absolute[i]);
    }
    if (o) {
        uint32_t *query = array_alloc(o->queries, sizeof(*query));
        for (enum pattern p = RANDOM; p < PATTERN_COUNT; ++p) {
            struct result expected = {DIGEST_INIT, 0};
            fill_queries(query, o->queries, n, p, o->seed, hot);
            for (size_t i = 0; i < o->queries; ++i)
                record(&expected, absolute[query[i]]);
            compare_batches(o, "offset", dataset, pattern_names[p], query, expected, methods, 5);
        }
        free(query);
    }
    for (size_t v = 0; v < 4; ++v)
        free(checkpoints[v]);
    free(stream);
}

enum distribution { SPARSE, HALF, DENSE, CLUSTERED, DISTRIBUTION_COUNT };
static const char *const distribution_names[] = {"sparse", "half", "dense", "clustered"};

static bool is_occupied(enum distribution d, uint32_t slot, uint64_t *state)
{
    switch (d) {
    case SPARSE: return random64(state) % 32 == 0;
    case HALF: return random64(state) % 2 == 0;
    case DENSE: return random64(state) % 10 != 0;
    case CLUSTERED: return slot % 131072 < 65536 && slot % 8192 < 6144;
    default: die("invalid distribution"); return false;
    }
}

static uint64_t payload_bytes(uint64_t *state)
{
    const uint64_t v = random64(state);
    if (v % 100 < 85)
        return 1 + ((v >> 32) % 96);
    if (v % 100 < 99)
        return 128 + ((v >> 32) % 8192);
    return 16384 + ((v >> 32) % 262144);
}

static void run_slots(const struct options *o, uint32_t slots)
{
    if (o->suite & RANK) {
        const uint32_t boundary[] = {0, 63, 64, 511, 512, 65535, 65536, 65539};
        const uint32_t full[] = {0, 1, 2, 3, 4, 5, 6, 7};
        run_rank(NULL, "empty", 8, boundary, 0);
        run_rank(NULL, "full", 8, full, 8);
        run_rank(NULL, "boundaries", 65540, boundary, 8);
    }
    if (o->suite & OFFSET) {
        uint64_t fixture[259] = {0, 0, 127, 255, 16638, 33022};
        const struct hot_window unused = {0, 0};
        for (size_t i = 6; i < 258; ++i)
            fixture[i] = fixture[i - 1] + i;
        fixture[258] = UINT64_MAX;
        run_offsets(NULL, "empty", fixture, 0, unused);
        run_offsets(NULL, "single", fixture, 1, unused);
        run_offsets(NULL, "boundaries", fixture, 259, unused);
    }
    uint32_t *positions = array_alloc(slots, sizeof(*positions));
    for (enum distribution d = SPARSE; d < DISTRIBUTION_COUNT; ++d) {
        uint64_t state = o->seed ^ ((uint64_t)d << 32);
        uint32_t occupied = 0;
        struct result slot_digest = {DIGEST_INIT, 0};
        for (uint32_t slot = 0; slot < slots; ++slot) {
            if (is_occupied(d, slot, &state)) {
                positions[occupied++] = slot;
                record(&slot_digest, slot);
            }
        }
        printf("# dataset=%s occupied=%" PRIu32 "/%" PRIu32 " positions_digest=%016" PRIx64 "\n",
               distribution_names[d], occupied, slots, slot_digest.digest);
        if (o->suite & RANK)
            run_rank(o, distribution_names[d], slots, positions, occupied);
        if ((o->suite & OFFSET) && occupied) {
            const struct hot_window window = centered_window(slots, positions[occupied / 2]);
            const uint32_t first = lower_bound(positions, occupied, window.first);
            const uint32_t end = lower_bound(positions, occupied, window.first + window.count);
            const struct hot_window hot = {first, end - first};
            state = o->seed ^ UINT64_C(0x7eacf13b23a641c2);
            uint64_t *absolute = array_alloc(occupied, sizeof(*absolute));
            for (uint32_t i = 1; i < occupied; ++i)
                absolute[i] = absolute[i - 1] + payload_bytes(&state);
            run_offsets(o, distribution_names[d], absolute, occupied, hot);
            free(absolute);
        } else if (o->suite & OFFSET) {
            printf("# offset dataset=%s skipped: no occupied slots\n", distribution_names[d]);
        }
    }
    free(positions);
}

static void usage(FILE *out)
{
    fputs("usage: fidx-micro {check|bench} [options]\n"
          "  --suite all|mod|rank|offset   (default all)\n"
          "  --rows N                   table sizing (default 262144)\n"
          "  --queries N                probes per sample (default 262144)\n"
          "  --seed N                   decimal or 0x hexadecimal (default 1)\n"
          "  --from N --to N            inclusive modulo row sweep (default 1..1000000)\n"
          "  --hashes N                 random hashes per swept divisor (default 32)\n"
          "  --repeats N                timed samples, 1..31 (default 7)\n",
          out);
}

static uint64_t parse_number(const char *arg)
{
    if (arg[0] < '0' || arg[0] > '9')
        die("expected an unsigned number");
    char *end;
    errno = 0;
    const int base = (arg[0] == '0' && (arg[1] == 'x' || arg[1] == 'X')) ? 16 : 10;
    const uintmax_t value = strtoumax(arg, &end, base);
    if (errno || *end || value > UINT64_MAX)
        die("invalid uint64_t argument");
    return (uint64_t)value;
}

static struct options parse_options(int argc, char **argv)
{
    struct options o = {
        .rows = 262144, .seed = 1, .from = 1, .to = 1000000, .hashes = 32,
        .queries = 262144, .repeats = 7, .suite = ALL
    };
    if (argc < 2 || (strcmp(argv[1], "check") && strcmp(argv[1], "bench"))) {
        usage(stderr);
        exit(EXIT_FAILURE);
    }
    o.timed = strcmp(argv[1], "bench") == 0;
    for (int i = 2; i < argc; i += 2) {
        const char *arg = argv[i];
        if (argc - i < 2)
            die("missing option value");
        const char *value = argv[i + 1];
        if (!strcmp(arg, "--suite")) {
            if (!strcmp(value, "all")) o.suite = ALL;
            else if (!strcmp(value, "mod")) o.suite = MOD;
            else if (!strcmp(value, "rank")) o.suite = RANK;
            else if (!strcmp(value, "offset")) o.suite = OFFSET;
            else die("unknown suite");
            continue;
        }
        const uint64_t n = parse_number(value);
        if (!strcmp(arg, "--rows")) o.rows = n;
        else if (!strcmp(arg, "--seed")) o.seed = n;
        else if (!strcmp(arg, "--from")) o.from = n;
        else if (!strcmp(arg, "--to")) o.to = n;
        else if (!strcmp(arg, "--hashes")) o.hashes = n;
        else if (!strcmp(arg, "--repeats") && n >= 1 && n <= MAX_REPEATS) o.repeats = (size_t)n;
        else if (!strcmp(arg, "--queries") && n >= 1 && n <= SIZE_MAX / sizeof(uint64_t))
            o.queries = (size_t)n;
        else die("unknown option or option value out of range");
    }
    if ((o.suite & MOD) && (!o.from || o.from > o.to))
        die("invalid modulo sweep: expected 1 <= from <= to");
    return o;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--help")) {
        usage(stdout);
        return EXIT_SUCCESS;
    }
    const struct options o = parse_options(argc, argv);
    const uint64_t slots = slot_count(o.rows);
    if ((o.suite & (RANK | OFFSET)) && slots > UINT32_MAX)
        die("rank and offset suites require a 32-bit slot universe");
#if defined(FIDX_WITH_CROARING) && defined(ROARING_VERSION)
    const char *backend = "croaring/" ROARING_VERSION;
#elif defined(FIDX_WITH_CROARING)
    const char *backend = "croaring";
#else
    const char *backend = "unavailable (plain bitmap only)";
#endif
    printf("# fidx-micro/v1 mode=%s rows=%" PRIu64 " slots=%" PRIu64 " seed=0x%016" PRIx64
           " roaring=%s\n", o.timed ? "bench" : "check", o.rows, slots, o.seed, backend);
    fputs("suite\tdataset\tpattern\tmethod\tqueries\tpayload_bytes\tresult_digest", stdout);
    if (o.timed)
        fputs("\tmin_ns_per_query\tmedian_ns_per_query\tsample_ns", stdout);
    putchar('\n');
    if (o.suite & MOD)
        run_mod(&o, slots);
    if (o.suite & (RANK | OFFSET))
        run_slots(&o, (uint32_t)slots);
    puts("# equality=ok");
    return EXIT_SUCCESS;
}
