#define _GNU_SOURCE
#include "lookup.c" /* Reuse the private v1 group verifier, not a second parser. */

#include <inttypes.h>
#include <roaring/roaring.h>
#include <roaring/roaring_version.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>

_Static_assert(ROARING_VERSION_MAJOR == 4 && ROARING_VERSION_MINOR == 3 &&
               ROARING_VERSION_REVISION == 12, "expected CRoaring 4.3.12 headers");

enum {
    SEG_BITS = 16, SEG_SLOTS = 1 << SEG_BITS, BENCH_CPU = 45,
    PROBES = 16384, HOT_POOL = 64, REPEATS = 7
};

typedef struct {
    roaring_bitmap_t *bitmap;
    uint32_t prefix;
} segment;

typedef struct {
    roaring_bitmap_t *whole;
    segment *segments;
    uint32_t nsegments;
    size_t portable, run_portable, chosen, segmented;
} representations;

static const char *active_path;
static uint32_t active_group;

static void require(bool ok, const char *why)
{
    if (!ok) {
        fprintf(stderr, "%s group %" PRIu32 ": %s\n", active_path, active_group, why);
        exit(1);
    }
}

static void require_status(fidx_status status, const char *where)
{
    if (status != FIDX_OK) {
        fprintf(stderr, "%s: %s\n", where, fidx_status_string(status));
        require(false, where);
    }
}

static void *allocate(size_t count, size_t element)
{
    void *p = calloc(count ? count : 1, element);
    require(p != NULL, "allocation");
    return p;
}

static uint8_t hex_digit(char c)
{
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    require(c >= 'a' && c <= 'f', "expected lowercase source SHA-256");
    return (uint8_t)(c - 'a' + 10);
}

static inline bool plain_has(const fx_group *g, uint32_t slot)
{
    return (g->bitmap[slot / 8] & (1u << (slot % 8))) != 0;
}

static inline int64_t plain_index(const fx_group *g, uint32_t slot)
{
    if (!plain_has(g, slot)) return -1;
    uint32_t block = slot / FX_RANK;
    return fx_u32(g->rank + (size_t)block * 4) + fx_pop(g->bitmap, block * FX_RANK, slot);
}

static inline bool segmented_has(const representations *r, uint32_t slot)
{
    const segment *s = &r->segments[slot >> SEG_BITS];
    return s->bitmap && roaring_bitmap_contains(s->bitmap, slot & (SEG_SLOTS - 1));
}

static inline int64_t segmented_index(const representations *r, uint32_t slot)
{
    const segment *s = &r->segments[slot >> SEG_BITS];
    if (!s->bitmap) return -1;
    int64_t index = roaring_bitmap_get_index(s->bitmap, slot & (SEG_SLOTS - 1));
    return index < 0 ? -1 : s->prefix + index;
}

static roaring_bitmap_t *portable_roundtrip(const uint32_t *positions, uint32_t n,
                                             size_t *normal, size_t *run, size_t *chosen)
{
    roaring_bitmap_t *base = roaring_bitmap_of_ptr(n, positions);
    require(base != NULL, "CRoaring build");
    roaring_bitmap_t *opt = roaring_bitmap_copy(base);
    require(opt != NULL, "CRoaring copy");
    roaring_bitmap_run_optimize(opt);
    *normal = roaring_bitmap_portable_size_in_bytes(base);
    *run = roaring_bitmap_portable_size_in_bytes(opt);
    *chosen = *run < *normal ? *run : *normal;
    const roaring_bitmap_t *selected = *run < *normal ? opt : base;
    char *buf = allocate(*chosen, 1);
    require(roaring_bitmap_portable_serialize(selected, buf) == *chosen, "portable write size");
    require(roaring_bitmap_portable_deserialize_size(buf, *chosen) == *chosen, "portable read size");
    roaring_bitmap_t *decoded = roaring_bitmap_portable_deserialize_safe(buf, *chosen);
    require(decoded && roaring_bitmap_equals(base, decoded), "portable round-trip equality");
    roaring_bitmap_free(opt);
    roaring_bitmap_free(base);
    free(buf);
    return decoded;
}

static representations build_representations(const uint32_t *positions, uint32_t n, uint32_t slots)
{
    representations r = {0};
    r.whole = portable_roundtrip(positions, n, &r.portable, &r.run_portable, &r.chosen);
    r.nsegments = fx_ceil(slots, SEG_SLOTS);
    r.segments = allocate(r.nsegments, sizeof(*r.segments));
    r.segmented = (size_t)r.nsegments * 8; /* u32 payload offset (or empty), u32 preceding rank. */
    uint32_t *local = allocate(n < SEG_SLOTS ? n : SEG_SLOTS, sizeof(*local));
    uint32_t at = 0;
    for (uint32_t i = 0; i < r.nsegments; ++i) {
        segment *s = &r.segments[i];
        s->prefix = at;
        while (at < n && (positions[at] >> SEG_BITS) == i) {
            local[at - s->prefix] = positions[at] & (SEG_SLOTS - 1);
            ++at;
        }
        if (at != s->prefix) {
            size_t normal, run, chosen;
            s->bitmap = portable_roundtrip(local, at - s->prefix, &normal, &run, &chosen);
            r.segmented += chosen;
        }
    }
    require(at == n, "segmented coverage");
    free(local);
    return r;
}

static void free_representations(representations *r)
{
    for (uint32_t i = 0; i < r->nsegments; ++i)
        if (r->segments[i].bitmap) roaring_bitmap_free(r->segments[i].bitmap);
    free(r->segments);
    roaring_bitmap_free(r->whole);
}

static void verify_slots(const fx_group *g, const representations *r, uint32_t slots, uint32_t n)
{
    uint32_t prefix = 0;
    for (uint32_t slot = 0; slot < slots; ++slot) {
        bool present = plain_has(g, slot);
        int64_t expected = present ? (int64_t)prefix : -1;
        require(roaring_bitmap_contains(r->whole, slot) == present &&
                segmented_has(r, slot) == present, "membership mismatch");
        require(plain_index(g, slot) == expected &&
                roaring_bitmap_get_index(r->whole, slot) == expected &&
                segmented_index(r, slot) == expected, "index mismatch");
        if (present)
            require(roaring_bitmap_rank(r->whole, slot) == (uint64_t)prefix + 1, "inclusive rank mismatch");
        prefix += present;
    }
    require(prefix == n && roaring_bitmap_get_cardinality(r->whole) == n, "cardinality mismatch");
}

typedef uint64_t (*probe_batch)(const fx_group *, const representations *, const uint32_t *, size_t);

/* Keep only one indirect dispatch per batch, with no RNG, printing, or checks in the loop. */
#define BATCH(name, expression) \
    static __attribute__((noinline)) uint64_t name(const fx_group *g, const representations *r, \
                                                  const uint32_t *probes, size_t count) \
    { \
        (void)g; \
        (void)r; \
        uint64_t sum = 0; \
        for (size_t i = 0; i < count; ++i) { \
            uint32_t slot = probes[i]; \
            sum += (uint64_t)(expression); \
        } \
        return sum; \
    }

BATCH(plain_contains_batch, plain_has(g, slot))
BATCH(roar_contains_batch, roaring_bitmap_contains(r->whole, slot))
BATCH(seg_contains_batch, segmented_has(r, slot))
BATCH(plain_index_batch, plain_index(g, slot) + 1)
BATCH(roar_index_batch, roaring_bitmap_get_index(r->whole, slot) + 1)
BATCH(roar_guard_batch, roaring_bitmap_contains(r->whole, slot) ?
                       roaring_bitmap_get_index(r->whole, slot) + 1 : 0)
BATCH(seg_index_batch, segmented_index(r, slot) + 1)
BATCH(load_batch, slot)
#undef BATCH

static const struct {
    const char *name;
    probe_batch run;
    enum { MEMBERSHIP, INDEX, CONTROL } kind;
} methods[] = {
    {"plain_has", plain_contains_batch, MEMBERSHIP},
    {"roar_has", roar_contains_batch, MEMBERSHIP},
    {"seg_has", seg_contains_batch, MEMBERSHIP},
    {"plain_index", plain_index_batch, INDEX},
    {"roar_index", roar_index_batch, INDEX},
    {"roar_guard", roar_guard_batch, INDEX},
    {"seg_index", seg_index_batch, INDEX},
    {"input_load", load_batch, CONTROL},
};

static uint64_t now_ns(void)
{
    struct timespec ts;
    int status = clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    require(status == 0, "clock_gettime");
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

static uint32_t bounded(uint64_t *state, uint32_t n)
{
    uint64_t x = (*state += UINT64_C(0x9e3779b97f4a7c15));
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    uint32_t value = (uint32_t)((x ^ (x >> 31)) >> 32);
    return (uint32_t)(((uint64_t)value * n) >> 32);
}

enum distribution { NEGATIVE, OCCUPIED, UNIFORM };

static uint32_t draw_slot(const uint32_t *positions, const uint32_t *negatives,
                          uint32_t n, uint32_t slots, enum distribution d, uint64_t *rng)
{
    if (d == OCCUPIED) return positions[bounded(rng, n)];
    if (d == NEGATIVE) return negatives[bounded(rng, slots - n)];
    return bounded(rng, slots);
}

static uint32_t lower_bound(const uint32_t *positions, uint32_t n, uint32_t slot)
{
    uint32_t begin = 0, end = n;
    while (begin < end) {
        uint32_t mid = begin + (end - begin) / 2;
        if (positions[mid] < slot) begin = mid + 1;
        else end = mid;
    }
    return begin;
}

static void time_group(const char *block, const char *column, const fx_group *g,
                       const representations *r, const uint32_t *positions, uint32_t n,
                       uint32_t slots)
{
    static const char *const names[] = {"negative", "occupied", "uniform"};
    enum { METHODS = sizeof(methods) / sizeof(methods[0]) };
    uint32_t *probes = allocate(PROBES, sizeof(*probes));
    uint32_t *negatives = allocate(slots - n, sizeof(*negatives));
    for (uint32_t slot = 0, hit = 0, miss = 0; slot < slots; ++slot) {
        if (hit < n && positions[hit] == slot) ++hit;
        else negatives[miss++] = slot;
    }

    for (unsigned d = NEGATIVE; d <= UNIFORM; ++d) {
        if ((d == OCCUPIED && !n) || (d == NEGATIVE && slots == n)) continue;
        for (unsigned hot = 0; hot < 2; ++hot) {
            uint64_t rng = UINT64_C(0x420b91dd38cf43fb) ^ ((uint64_t)active_group << 32)
                           ^ ((uint64_t)d << 1) ^ hot;
            uint32_t pool[HOT_POOL];
            if (hot)
                for (size_t i = 0; i < HOT_POOL; ++i)
                    pool[i] = draw_slot(positions, negatives, n, slots, d, &rng);
            uint64_t expected[3] = {0};
            for (size_t i = 0; i < PROBES; ++i) {
                uint32_t slot = hot ? pool[bounded(&rng, HOT_POOL)] :
                                      draw_slot(positions, negatives, n, slots, d, &rng);
                probes[i] = slot;
                uint32_t pos = lower_bound(positions, n, slot);
                if (pos < n && positions[pos] == slot) {
                    ++expected[MEMBERSHIP];
                    expected[INDEX] += (uint64_t)pos + 1;
                }
                expected[CONTROL] += slot;
            }
            require(d != NEGATIVE || !expected[MEMBERSHIP], "negative stream");
            require(d != OCCUPIED || expected[MEMBERSHIP] == PROBES, "occupied stream");

            uint64_t elapsed[REPEATS][METHODS];
            unsigned order[METHODS];
            for (unsigned i = 0; i < METHODS; ++i) order[i] = i;
            for (unsigned rep = 0; rep < REPEATS; ++rep) {
                for (unsigned i = METHODS - 1; i > 0; --i) {
                    unsigned j = bounded(&rng, i + 1), tmp = order[i];
                    order[i] = order[j];
                    order[j] = tmp;
                }
                for (unsigned i = 0; i < METHODS; ++i) {
                    unsigned j = order[i];
                    probe_batch run = methods[j].run;
                    require(run(g, r, probes, PROBES) == expected[methods[j].kind], "warmup checksum");
                    uint64_t start = now_ns();
                    uint64_t sum = run(g, r, probes, PROBES);
                    elapsed[rep][j] = now_ns() - start;
                    require(sum == expected[methods[j].kind], "timed checksum");
                }
            }
            for (unsigned rep = 0; rep < REPEATS; ++rep)
                for (unsigned j = 0; j < METHODS; ++j)
                    printf("time\t%s\t%s\t%" PRIu32 "\t%s_%s\t%s\t%u\t%u\t%" PRIu64 "\t%" PRIu64 "\n",
                           block, column, active_group, names[d], hot ? "hot" : "random",
                           methods[j].name, rep, PROBES, expected[MEMBERSHIP], elapsed[rep][j]);
        }
    }
    free(negatives);
    free(probes);
}

int main(int argc, char **argv)
{
    active_path = argc >= 5 ? argv[4] : "command";
    require((argc == 5 || (argc == 6 && !strcmp(argv[5], "--time"))) && strlen(argv[3]) == 64,
            "usage: bench BLOCK COLUMN SOURCE_SHA256 FIDX_FILE [--time]");
    cpu_set_t affinity;
    require(!sched_getaffinity(0, sizeof(affinity), &affinity) && CPU_COUNT(&affinity) == 1 &&
            CPU_ISSET(BENCH_CPU, &affinity) && sched_getcpu() == BENCH_CPU, "pin the process to CPU45");
    uint8_t source[FIDX_SOURCE_BYTES];
    for (size_t i = 0; i < sizeof(source); ++i)
        source[i] = (uint8_t)(hex_digit(argv[3][2 * i]) * 16 + hex_digit(argv[3][2 * i + 1]));

    fidx_reader *reader;
    require_status(fidx_reader_open(&reader, active_path, source, argv[2]), "column header");
    require(reader->hash == FIDX_HASH_XXH64, "expected XXH64");
    struct stat st;
    require(!fstat(reader->fd, &st), "fstat");
    printf("file\t%s\t%s\t%s\t%jd\t%" PRIu32 "\n",
           argv[1], argv[2], argv[3], (intmax_t)st.st_size, reader->groups);
    for (active_group = 0; active_group < reader->groups; ++active_group) {
        const fx_entry *entry = &reader->directory[active_group];
        if (!entry->size) continue;
        fx_group g = {0};
        require_status(read_group(reader, active_group, &g), "column group");
        uint32_t slots = fx_slots(entry->rows), n = fx_u32(g.raw);
        uint32_t *positions = allocate(n, sizeof(*positions));
        uint32_t seen = 0;
        for (uint32_t slot = 0; slot < slots; ++slot)
            if (plain_has(&g, slot)) {
                require(seen < n, "extra occupied slot");
                positions[seen++] = slot;
            }
        require(seen == n, "missing occupied slot");
        representations r = build_representations(positions, n, slots);
        verify_slots(&g, &r, slots, n);
        size_t plain = fx_bitmap_bytes(slots);
        if (reader->version == FX_V2) {
            if (g.expanded) {
                const uint8_t *stored = g.raw + FX_GROUP_HEADER;
                size_t size = (size_t)(g.offsets - stored);
                require(size == r.portable && size < plain, "Roaring layout choice");
                roaring_bitmap_t *decoded =
                    roaring_bitmap_portable_deserialize_safe((const char *)stored, size);
                require(decoded && roaring_bitmap_equals(decoded, r.whole), "Roaring wire parity");
                roaring_bitmap_free(decoded);
            } else {
                require(plain <= r.portable, "raw layout choice");
            }
        }
        size_t best = plain < r.chosen ? plain : r.chosen;
        printf("group\t%s\t%s\t%" PRIu32 "\t%" PRIu32 "\t%" PRIu32 "\t%" PRIu32
               "\t%" PRIu32 "\t%" PRIu32 "\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\n",
               argv[1], argv[2], active_group, entry->rows, slots, n, entry->size,
               slots / 8, plain, r.portable, r.run_portable, r.chosen, r.segmented,
               1 + (best < r.segmented ? best : r.segmented),
               1 + (plain < r.chosen ? plain : r.chosen));
        if (argc == 6) time_group(argv[1], argv[2], &g, &r, positions, n, slots);
        free_representations(&r);
        free(positions);
        free(g.raw);
        free(g.expanded);
    }
    fidx_reader_close(reader);
    return 0;
}
