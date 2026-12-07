#include "v3.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static uint64_t seed, state;
static const uint8_t source[32] = {1, 2, 3};
static const uint8_t other_source[32] = {4};

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "DST seed=%" PRIu64 " line=%d: %s\n", seed, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

static uint64_t random64(void)
{
    uint64_t z = (state += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

static void put(fidx_writer *w, const char *key)
{
    CHECK(fidx_writer_add(w, key, key ? strlen(key) : 0) == FIDX_OK);
}

static fidx_status lookup(fidx_reader *r, uint32_t g, uint32_t n, fidx_predicate p,
                          const char *text, fidx_rows *res)
{
    return fidx_lookup(r, g, n, p, text, strlen(text), res);
}

static bool contains(const fidx_rows *res, uint32_t row)
{
    for (uint32_t i = 0; i < res->count; ++i)
        if (res->rows[i] == row) return true;
    return false;
}

static void collision_keys(char a[32], char b[32], char c[32])
{
    fx_pipeline pipeline = {0};
    uint32_t slots = fx_slots(2000);
    strcpy(a, "collision-anchor");
    uint64_t anchor = fx_hash(a, strlen(a), pipeline, FIDX_HASH_FNV_MIX, seed) % slots;
    bool collided = false;
    for (uint32_t i = 0; i < 1000000; ++i) {
        char key[32];
        snprintf(key, sizeof(key), "distinct-%" PRIu32, i);
        if (fx_hash(key, strlen(key), pipeline, FIDX_HASH_FNV_MIX, seed) % slots == anchor) {
            strcpy(b, key);
            collided = true;
        } else {
            strcpy(c, key);
        }
        if (collided && i) return;
    }
    CHECK(false);
}

static fidx_reader *boundaries(const char *path)
{
    const uint32_t groups[] = {1023, 2000, 2000, 2000, 2000, 1024};
    fidx_writer *w;
    CHECK(fidx_writer_open(&w, path, source, "domain", "h(r)", seed, 6, groups) == FIDX_OK);
    CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_INVALID);
    CHECK(fidx_writer_skip(w) == FIDX_OK);
    char a[32], b[32], c[32] = {0};
    collision_keys(a, b, c);
    CHECK(*c);
    for (uint32_t g = 1; g < 6; ++g) {
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        for (uint32_t i = 0; i < groups[g]; ++i) {
            const char *key = NULL;
            if (g == 1 && i < 62) key = i < 31 ? a : b;
            if (g == 2 && i < 60) key = i < 30 ? a : b;
            if (g == 3 && i < 2) key = c;
            if (g == 4 && i < 3) key = c;
            if (g == 5 && i == 1023) key = "";
            put(w, key);
        }
        CHECK(fidx_writer_end(w) == FIDX_OK);
    }
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);

    fidx_reader *r = NULL;
    CHECK(fidx_reader_open(&r, path, other_source, "domain") == FIDX_MISMATCH && !r);
    CHECK(fidx_reader_open(&r, path, source, "url_uri") == FIDX_MISMATCH && !r);
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    fidx_rows hit;
    CHECK(lookup(r, 0, 1023, FIDX_EQ, a, &hit) == FIDX_UNAVAILABLE && !hit.rows);
    CHECK(lookup(r, 1, 1024, FIDX_EQ, a, &hit) == FIDX_MISMATCH && !hit.rows);
    CHECK(lookup(r, 1, 2000, FIDX_EQ, a, &hit) == FIDX_UNAVAILABLE);
    CHECK(hit.count == 62 && !hit.rows);
    CHECK(lookup(r, 1, 2000, FIDX_EQ, c, &hit) == FIDX_OK && !hit.count);
    CHECK(lookup(r, 2, 2000, FIDX_EQ, a, &hit) == FIDX_OK && hit.count == 60);
    for (uint32_t i = 0; i < 60; ++i) CHECK(hit.rows[i] == i);
    fidx_rows_free(&hit);
    CHECK(lookup(r, 5, 1024, FIDX_EQ, "", &hit) == FIDX_OK && hit.count == 1);
    CHECK(hit.rows[0] == 1023);
    fidx_rows_free(&hit);
    fidx_term t = {r, FIDX_EQ, c, strlen(c)};
    CHECK(fidx_and(3, 2000, &t, 1, &hit) == FIDX_OK && hit.count == 2);
    fidx_rows_free(&hit);
    CHECK(fidx_and(4, 2000, &t, 1, &hit) == FIDX_UNAVAILABLE && !hit.rows);
    const fidx_term and[] = {t, {r, FIDX_EQ, a, strlen(a)}, {NULL, FIDX_EQ, NULL, 0}};
    CHECK(fidx_and(2, 2000, and, 3, &hit) == FIDX_OK && !hit.count);
    uint64_t reads = fidx_reader_io_stats(r).group_reads;
    CHECK(lookup(r, 1, 2000, FIDX_EQ, a, &hit) == FIDX_UNAVAILABLE && hit.count == 62);
    CHECK(lookup(r, 5, 1024, FIDX_EQ, "", &hit) == FIDX_OK && hit.count == 1);
    fidx_rows_free(&hit);
    CHECK(fidx_reader_io_stats(r).group_reads == reads);
    fidx_reader_set_cache_bytes(r, 0);
    CHECK(lookup(r, 5, 1024, FIDX_EQ, "", &hit) == FIDX_OK && hit.count == 1);
    fidx_rows_free(&hit);
    CHECK(fidx_reader_io_stats(r).group_reads == reads);
    CHECK(lookup(r, 1, 2000, FIDX_EQ, a, &hit) == FIDX_UNAVAILABLE && hit.count == 62);
    CHECK(lookup(r, 5, 1024, FIDX_EQ, "", &hit) == FIDX_OK && hit.count == 1);
    fidx_rows_free(&hit);
    CHECK(fidx_reader_io_stats(r).group_reads == reads + 2);
    return r;
}

static void intersection(const char *a, const char *b)
{
    const uint32_t n = 2000;
    const uint32_t groups[] = {n, n};
    fidx_writer *w;
    CHECK(fidx_writer_open(&w, a, source, "a", "h(r)", seed, 2, groups) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < n; ++i) put(w, i < 40 ? "a" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < n; ++i) put(w, i < 80 ? "a" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    CHECK(fidx_writer_open(&w, b, source, "b", "h(sub(r, 0, 19))", seed, 2, groups) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < n; ++i)
        put(w, i >= 39 && i < 78 ? "1234567890123456789/path" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < n; ++i) put(w, i == 79 ? "1234567890123456789/path" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    fidx_reader *r[2];
    CHECK(fidx_reader_open(&r[0], a, source, "a") == FIDX_OK);
    CHECK(fidx_reader_open(&r[1], b, source, "b") == FIDX_OK);
    fidx_term terms[] = {{r[0], FIDX_EQ, "a", 1}, {r[1], FIDX_PREFIX, "1234567890123456789", 19}};
    fidx_rows hit;
    CHECK(fidx_and(0, n, terms, 1, &hit) == FIDX_UNAVAILABLE);
    CHECK(fidx_and(0, n, terms + 1, 1, &hit) == FIDX_UNAVAILABLE);
    CHECK(fidx_and(0, n, terms, 2, &hit) == FIDX_OK && hit.count == 1 && hit.rows[0] == 39);
    fidx_rows_free(&hit);
    CHECK(fidx_and(1, n, terms, 1, &hit) == FIDX_UNAVAILABLE);
    CHECK(fidx_and(1, n, terms, 2, &hit) == FIDX_OK && hit.count == 1 && hit.rows[0] == 79);
    fidx_rows_free(&hit);
    terms[1].key_size = 18;
    CHECK(fidx_and(0, n, terms, 2, &hit) == FIDX_UNAVAILABLE);
    for (unsigned i = 0; i < 2; ++i) fidx_reader_close(r[i]);
}

static void sliced(const char *path, fidx_hash hash)
{
    const uint32_t n = 4096;
    fidx_writer *w;
    CHECK(fidx_writer_open_hash(&w, path, source, "uri", "h(sub(r, 0, 19))",
                                hash, seed, 1, &n) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_OK);
    char values[4096][48];
    int32_t offsets[4098];
    uint8_t validity[513] = {0};
    char data[sizeof(values)];
    uint32_t bytes = 0;
    offsets[0] = offsets[1] = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t family = (uint32_t)(random64() % 303);
        if (i % 41 == 0) family = 303;
        if (i % 31 == 0) {
            *values[i] = 0;
        } else {
            int written = snprintf(values[i], sizeof(values[i]), "/%018" PRIu32 "/%" PRIu32,
                                   family, (uint32_t)random64());
            CHECK(written > 0 && (size_t)written < sizeof(values[i]));
            memcpy(data + bytes, values[i], (size_t)written);
            bytes += (uint32_t)written;
            validity[(i + 1) / 8] |= (uint8_t)(1u << ((i + 1) % 8));
        }
        offsets[i + 2] = (int32_t)bytes;
    }
    CHECK(fidx_writer_batch(w, n, offsets, sizeof(offsets) - 1, 4, data, bytes,
                            validity, sizeof(validity), 1) == FIDX_INVALID);
    CHECK(fidx_writer_batch(w, n, offsets, sizeof(offsets), 4, data, bytes,
                            validity, sizeof(validity) - 1, 1) == FIDX_INVALID);
    CHECK(fidx_writer_batch(w, n, offsets, sizeof(offsets), 4, data, bytes,
                            validity, sizeof(validity), 1) == FIDX_OK);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "uri") == FIDX_OK);
    for (unsigned q = 0; q < 512; ++q) {
        char term[48];
        uint32_t row = (uint32_t)(random64() % n);
        fidx_predicate mode = (q % 2 == 0 || !*values[row]) ? FIDX_EQ : FIDX_PREFIX;
        if (q % 7 == 0) strcpy(term, "/000010000000000000/no-match");
        else strcpy(term, values[row]);
        if (mode == FIDX_PREFIX) term[19] = 0;
        fidx_rows hit;
        fidx_status status = lookup(r, 0, n, mode, term, &hit);
        CHECK(status == FIDX_OK || status == FIDX_UNAVAILABLE);
        uint32_t expected = 0, found = 0;
        for (uint32_t j = 0; j < n; ++j) {
            if (!*values[j]) continue;
            bool matches = mode == FIDX_EQ ? !strcmp(values[j], term) :
                                            !strncmp(values[j], term, strlen(term));
            expected += matches;
            if (matches && (status != FIDX_OK || contains(&hit, j))) ++found;
        }
        CHECK(found == expected);
        if (status == FIDX_OK)
            for (uint32_t i = 1; i < hit.count; ++i) CHECK(hit.rows[i - 1] < hit.rows[i]);
        fidx_rows_free(&hit);
    }
    fidx_rows hit;
    CHECK(lookup(r, 0, n, FIDX_PREFIX, "/000", &hit) == FIDX_UNAVAILABLE);
    fidx_reader_close(r);
}

static uint8_t *entire_file(const char *path, size_t *n)
{
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    struct stat st;
    CHECK(!fstat(fd, &st) && st.st_size > 0);
    *n = (size_t)st.st_size;
    uint8_t *bytes = malloc(*n);
    CHECK(bytes && fx_read(fd, bytes, *n, 0) == FIDX_OK);
    CHECK(!close(fd));
    return bytes;
}

typedef struct {
    const fx_buf *image;
    unsigned header_reads, max_batch, releases;
    bool fail_batch;
} test_storage;

static fidx_status test_read_ranges(void *context, const fidx_io_range *ranges, size_t count)
{
    test_storage *s = context;
    if (count > s->max_batch) s->max_batch = (unsigned)count;
    if (s->fail_batch && count > 1) return FIDX_IO;
    for (size_t i = 0; i < count; ++i) {
        size_t at = (size_t)ranges[i].offset, n = ranges[i].size;
        CHECK(at <= s->image->n && n <= s->image->n - at);
        if (!at) ++s->header_reads;
        memcpy(ranges[i].destination, s->image->p + at, n);
    }
    return FIDX_OK;
}

static void test_storage_release(void *context)
{
    ++((test_storage *)context)->releases;
}

#ifdef FIDX_VERIFY_QUERY_COST
void begin_query_count(void);
void end_query_count(void);
#endif

static void scratch_queries(fidx_reader *r, fidx_reader *second, uint32_t rows)
{
    fidx_rows hit;
    fidx_scratch *scratch;
    CHECK(fidx_scratch_open(&scratch) == FIDX_OK);
    CHECK(fidx_lookup_into(r, 0, rows, FIDX_EQ, "key", 3, scratch, &hit) == FIDX_NOMEM && !hit.rows);
    fidx_term terms[12];
    for (size_t i = 0; i < 12; ++i) terms[i] = (fidx_term){r, FIDX_EQ, "key", 3};
    CHECK(fidx_and_into(0, rows, terms, 12, scratch, &hit) == FIDX_NOMEM && !hit.rows);
    CHECK(fidx_scratch_reserve(scratch, rows, 12) == FIDX_OK);
    fidx_prepared_key prepared;
    CHECK(fidx_key_prepare(r, FIDX_EQ, "key", 3, &prepared) == FIDX_OK);
    fidx_group_probe probes[2];
    const uint32_t counts[] = {rows, rows};
    CHECK(fidx_probe_groups(second, &prepared, 0, 2, counts, probes) == FIDX_MISMATCH);
#ifdef FIDX_VERIFY_QUERY_COST
    begin_query_count();
#endif
    for (unsigned i = 0; i < 100; ++i) {
        CHECK(fidx_probe_groups(r, &prepared, 0, 2, counts, probes) == FIDX_OK);
        CHECK(probes[0].status == FIDX_OK && probes[0].count == 1);
        CHECK(probes[1].status == FIDX_OK && probes[1].count == 1);
        CHECK(fidx_lookup_into(r, 1, rows, FIDX_EQ, "multi", 5, scratch, &hit) == FIDX_OK &&
              hit.count == 2 && hit.rows[0] == 8 && hit.rows[1] == 9);
        CHECK(fidx_lookup_into(r, 1, rows, FIDX_EQ, "absent", 6, scratch, &hit) == FIDX_OK && !hit.count);
        CHECK(fidx_and_into(0, rows, terms, 12, scratch, &hit) == FIDX_OK && hit.count == 1 &&
              hit.rows[0] == 0);
    }
#ifdef FIDX_VERIFY_QUERY_COST
    end_query_count();
#endif
    fidx_scratch_close(scratch);
}

static void block_package(const char *a, const char *b, const char *out, uint8_t version)
{
    bool aligned = fx_tiered(version);
    uint32_t rows = 1024, counts[] = {rows, rows};
    const char *names[] = {"a", "uri"}, *paths[] = {a, b};
    fx_buf block = {0};
    uint8_t header[FX_BLOCK_PREFIX + 2 * FX_BLOCK_ENTRY + 4 + FX_CRC] = {0};
    memcpy(header, "FIDB", 4);
    fx_put32(header + 4, aligned ? 2 : 1);
    fx_put32(header + 8, sizeof(header));
    fx_put32(header + 12, 2);
    memcpy(header + 16, source, FIDX_SOURCE_BYTES);
    CHECK(fx_append(&block, header, sizeof(header)));
    size_t entry = FX_BLOCK_PREFIX;
    for (unsigned i = 0; i < 2; ++i) {
        fidx_writer *w;
        CHECK(fidx_writer_open(&w, paths[i], source, names[i], "h(r)", seed, 2, counts) == FIDX_OK);
        if (version == FX_V4) CHECK(fidx_writer_use_v4(w) == FIDX_OK);
        else if (aligned) CHECK(fidx_writer_use_v3(w) == FIDX_OK);
        else if (i == 0) CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_OK);
        for (uint32_t g = 0; g < 2; ++g) {
            CHECK(fidx_writer_begin(w) == FIDX_OK);
            for (uint32_t row = 0; row < rows; ++row)
                put(w, row == i + g ? "key" : aligned && row >= 8 && row < 10 ? "multi" : NULL);
            CHECK(fidx_writer_end(w) == FIDX_OK);
        }
        CHECK(fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
        size_t n, name_len = strlen(names[i]);
        uint8_t *bytes = entire_file(paths[i], &n);
        if (aligned) {
            const uint8_t zeros[64] = {0};
            CHECK(fx_append(&block, zeros, (64 - block.n % 64) % 64));
        }
        fx_put64(block.p + entry, block.n);
        fx_put64(block.p + entry + 8, n);
        fx_put32(block.p + entry + 16, (uint32_t)name_len);
        memcpy(block.p + entry + FX_BLOCK_ENTRY, names[i], name_len);
        entry += FX_BLOCK_ENTRY + name_len;
        CHECK(fx_append(&block, bytes, n));
        free(bytes);
    }
    CHECK(entry == sizeof(header) - FX_CRC);
    fx_put32(block.p + entry, fx_crc(block.p, entry));
    int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && fx_write(fd, block.p, block.n, 0));
    fidx_reader *r;
    fidx_rows hit;
    CHECK(fidx_reader_open(&r, out, other_source, "a") == FIDX_MISMATCH && !r);
    CHECK(fidx_reader_open(&r, out, source, "n/a") == FIDX_MISMATCH && !r);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(fidx_reader_open(&r, out, source, names[i]) == FIDX_OK);
        CHECK(lookup(r, 0, rows, FIDX_EQ, "key", &hit) == FIDX_OK &&
              hit.count == 1 && hit.rows[0] == i);
        fidx_rows_free(&hit);
        fidx_reader_close(r);
    }
    if (aligned) {
        fidx_block *shared;
        fidx_reader *second;
        CHECK(fidx_block_open(&shared, out, source) == FIDX_OK);
        CHECK(fidx_block_column(shared, names[0], &r) == FIDX_OK);
        CHECK(fidx_block_column(shared, names[1], &second) == FIDX_OK);
        fidx_block_close(shared);
        scratch_queries(r, second, rows);
        fidx_reader_close(r);
        fidx_reader_close(second);

        test_storage provider = {.image = &block};
        const fidx_io io = {NULL, test_read_ranges, test_storage_release};
        CHECK(fidx_block_open_io(&shared, block.n, &io, &provider, source) == FIDX_OK);
        CHECK(fidx_block_column(shared, names[0], &r) == FIDX_OK);
        CHECK(fidx_block_column(shared, names[1], &second) == FIDX_OK && provider.header_reads == 2);
        fidx_block_close(shared);
        CHECK(!provider.releases);
        scratch_queries(r, second, rows);
        CHECK(provider.max_batch == 2);
        provider.fail_batch = true;
        scratch_queries(r, second, rows);
        fidx_reader_close(r);
        CHECK(!provider.releases);
        fidx_reader_close(second);
        CHECK(provider.releases == 1);

        uint8_t invalid_pad = 1;
        CHECK(fx_write(fd, &invalid_pad, 1, sizeof(header)));
        CHECK(fidx_block_open(&shared, out, source) == FIDX_CORRUPT && !shared);
        invalid_pad = 0;
        CHECK(fx_write(fd, &invalid_pad, 1, sizeof(header)));
    }
    /* Overlapping ranges are rejected even with a recomputed directory CRC. */
    fx_put64(block.p + FX_BLOCK_PREFIX + FX_BLOCK_ENTRY + 1, sizeof(header));
    fx_put32(block.p + entry, fx_crc(block.p, entry));
    CHECK(fx_write(fd, block.p, entry + FX_CRC, 0));
    CHECK(fidx_reader_open(&r, out, source, "a") == FIDX_CORRUPT && !r);
    CHECK(!close(fd));
    free(block.p);
}

static void negative_cache(const char *path)
{
    const uint32_t n = 4096, group_rows[] = {n, n};
    fidx_writer *w;
    CHECK(fidx_writer_open(&w, path, source, "domain", "h(r)", seed, 2, group_rows) == FIDX_OK);
    uint32_t slots = fx_slots(n);
    bool *occupied = calloc(slots, sizeof(*occupied));
    CHECK(occupied);
    for (uint32_t row = 0; row < 512; ++row) {
        char key[32];
        snprintf(key, sizeof(key), "cache-%" PRIu32, row);
        occupied[fx_hash(key, strlen(key), (fx_pipeline){0}, FIDX_HASH_FNV_MIX, seed) % slots] = true;
    }
    char absent[32];
    uint32_t probe = 0;
    do {
        snprintf(absent, sizeof(absent), "absent-%" PRIu32, probe++);
        CHECK(probe < 10000);
    } while (occupied[fx_hash(absent, strlen(absent), (fx_pipeline){0}, FIDX_HASH_FNV_MIX, seed) % slots]);
    free(occupied);
    for (uint32_t g = 0; g < 2; ++g) {
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        for (uint32_t row = 0; row < n; ++row) {
            char key[32];
            snprintf(key, sizeof(key), "cache-%" PRIu32, row % 512);
            put(w, g == 1 && row == 0 ? absent : key);
        }
        CHECK(fidx_writer_end(w) == FIDX_OK);
    }
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    size_t file_bytes;
    uint8_t *bytes = entire_file(path, &file_bytes);
    size_t groups_bytes = file_bytes - fx_u32(bytes + 8);
    free(bytes);
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    /* Both payloads alone consume this budget. Only one fits when cache
     * entry overhead is included, and the older bitmap can be retained. */
    fidx_reader_set_cache_bytes(r, groups_bytes);
    fidx_rows out;
    for (uint32_t g = 0; g < 2; ++g) {
        CHECK(lookup(r, g, n, FIDX_EQ, g ? absent : "cache-0", &out) == FIDX_OK && contains(&out, 0));
        fidx_rows_free(&out);
    }
    CHECK(fidx_reader_io_stats(r).group_reads == 2);
    CHECK(lookup(r, 0, n, FIDX_EQ, absent, &out) == FIDX_OK && !out.count);
    CHECK(fidx_reader_io_stats(r).group_reads == 2);
    CHECK(lookup(r, 0, n, FIDX_EQ, "cache-0", &out) == FIDX_OK && contains(&out, 0));
    fidx_rows_free(&out);
    CHECK(fidx_reader_io_stats(r).group_reads == 3);
    CHECK(lookup(r, 1, n, FIDX_EQ, absent, &out) == FIDX_OK && contains(&out, 0));
    fidx_rows_free(&out);
    CHECK(fidx_reader_io_stats(r).group_reads == 4);
    fidx_reader_set_cache_bytes(r, 0);
    CHECK(lookup(r, 0, n, FIDX_EQ, absent, &out) == FIDX_OK && !out.count);
    CHECK(fidx_reader_io_stats(r).group_reads == 5);
    fidx_reader_close(r);
}

static void fast_wire(const char *column, const char *package, const char *mapped, uint8_t version)
{
    const uint32_t rows = 1024;
    const uint8_t map_bytes[] = {0, 1, 5, 3, 0};
    fidx_writer *w;
    CHECK(fidx_writer_open_hash(&w, column, source, "key", "h(r)", FIDX_HASH_XXH64, seed, 1,
                                &rows) == FIDX_OK);
    CHECK((version == FX_V6 ? fidx_writer_use_v6(w) : fidx_writer_use_v5(w)) == FIDX_OK &&
          fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < rows; ++i) put(w, i < 101 ? "present" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK);
    CHECK(fidx_block_commit(package, &w, 1) == FIDX_OK);
    CHECK(fidx_block_commit_with_page_map(mapped, &w, 1, NULL, sizeof(map_bytes)) == FIDX_INVALID);
    CHECK(fidx_block_commit_with_page_map(mapped, &w, 1, map_bytes, sizeof(map_bytes)) == FIDX_OK);
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);

    const char *paths[] = {column, package, mapped};
    for (unsigned i = 0; i < 3; ++i) {
        const char *path = paths[i];
        size_t size;
        uint8_t *image = entire_file(path, &size);
        bool shared = i && version == FX_V6;
        if (shared) CHECK(!memcmp(image, "FIDX", 4) && fx_u32(image + 4) == FX_BLOCK_FIDX);
        size_t prefix = shared ? FX_SHARED_PREFIX + 4 : i == 2 ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX;
        size_t member = i ? (size_t)fx_u64(image + prefix) : 0;
        size_t directory = shared ? member : member + fx_u32(image + member + 8);
        CHECK(fidx_verify_file(path) == FIDX_OK);
        fidx_reader *r;
        CHECK(fidx_reader_open_ex(&r, path, source, "key", FIDX_OPEN_VERIFY) == FIDX_OK);
        fidx_rows hit;
        CHECK(lookup(r, 0, rows, FIDX_EQ, "present", &hit) == FIDX_OK && hit.count == 101);
        fidx_rows_free(&hit);
        fidx_reader_close(r);

        int fd = open(path, O_RDWR);
        CHECK(fd >= 0);
        if (i) {
            fidx_block *block;
            const uint8_t *map;
            size_t length;
            CHECK(fidx_block_page_map(NULL, &map, &length) == FIDX_INVALID && !map && !length);
            CHECK(fidx_block_open(&block, path, source) == FIDX_OK);
            if (i == 1) {
                CHECK(fidx_block_page_map(block, &map, &length) == FIDX_UNAVAILABLE && !map && !length);
            } else {
                CHECK(fidx_block_page_map(block, &map, &length) == FIDX_OK);
                CHECK(length == sizeof(map_bytes) && !memcmp(map, map_bytes, length));
            }
            fidx_block_close(block);
            if (shared) {
                /* Retag the unchanged layout as legacy FIDB v5, then reseal. */
                memcpy(image, "FIDB", 4);
                fx_put32(image + 4, FX_BLOCK_SHARED);
                fx_put32(image + size - FX_CRC, fx_crc32c(0, image, size - FX_CRC));
                CHECK(fx_write(fd, image, size, 0));
                CHECK(fidx_verify_file(path) == FIDX_OK);
                CHECK(fidx_reader_open_ex(&r, path, source, "key", FIDX_OPEN_VERIFY) == FIDX_OK);
                CHECK(lookup(r, 0, rows, FIDX_EQ, "present", &hit) == FIDX_OK && hit.count == 101);
                fidx_rows_free(&hit);
                fidx_reader_close(r);
                CHECK(fidx_block_open_ex(&block, path, source, FIDX_OPEN_VERIFY) == FIDX_OK);
                if (i == 2) {
                    CHECK(fidx_block_page_map(block, &map, &length) == FIDX_OK &&
                          length == sizeof(map_bytes) && !memcmp(map, map_bytes, length));
                }
                fidx_block_close(block);
                memcpy(image, "FIDX", 4);
                fx_put32(image + 4, FX_BLOCK_FIDX);
                fx_put32(image + size - FX_CRC, fx_crc32c(0, image, size - FX_CRC));
                CHECK(fx_write(fd, image, size, 0));
                const uint32_t versions[] = {0, 5, 6, 8, 0x107};
                for (size_t j = 0; j < sizeof(versions) / sizeof(*versions); ++j) {
                    uint8_t bad[4];
                    fx_put32(bad, versions[j]);
                    CHECK(fx_write(fd, bad, sizeof(bad), 4));
                    CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                    CHECK(fidx_reader_open(&r, path, source, "key") == FIDX_CORRUPT && !r);
                    CHECK(fidx_verify_file(path) == FIDX_CORRUPT);
                }
                CHECK(fx_write(fd, image + 4, 4, 4));
                CHECK(fx_write(fd, "FIDB", 4, 0));
                CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                CHECK(fidx_reader_open(&r, path, source, "key") == FIDX_CORRUPT && !r);
                CHECK(fidx_verify_file(path) == FIDX_CORRUPT);
                CHECK(fx_write(fd, image, 4, 0));
                const size_t invalid[] = {68, 83, prefix + 24, prefix + 28, prefix + 30,
                                          prefix + FX_SHARED_COLUMN + 3 + 4};
                for (size_t j = 0; j < sizeof(invalid) / sizeof(*invalid); ++j) {
                    uint8_t bad = 0xff;
                    CHECK(fx_write(fd, &bad, 1, invalid[j]));
                    CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                    CHECK(fx_write(fd, image + invalid[j], 1, invalid[j]));
                }
                uint8_t nul = 0;
                CHECK(fx_write(fd, &nul, 1, prefix + FX_SHARED_COLUMN));
                CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                CHECK(fx_write(fd, image + prefix + FX_SHARED_COLUMN, 1, prefix + FX_SHARED_COLUMN));
            }
            if (i == 2) {
                uint64_t at = fx_u64(image + 48);
                uint8_t bad[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
                CHECK(fx_write(fd, bad, 1, at));
                CHECK(fidx_verify_file(path) == FIDX_CORRUPT);
                CHECK(fidx_block_open_ex(&block, path, source, FIDX_OPEN_VERIFY) == FIDX_CORRUPT && !block);
                CHECK(fx_write(fd, map_bytes, sizeof(map_bytes), at));
                CHECK(fx_write(fd, bad, sizeof(bad), 48));
                CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                CHECK(fx_write(fd, image + 48, sizeof(bad), 48));
                CHECK(fx_write(fd, bad, sizeof(bad), 56));
                CHECK(fidx_block_open(&block, path, source) == FIDX_CORRUPT && !block);
                CHECK(fx_write(fd, image + 56, sizeof(bad), 56));
                CHECK(fidx_verify_file(path) == FIDX_OK);
            }
        }
        const size_t flips[] = {0, 4, member + 8, directory, size - 40, size - 1};
        for (size_t j = 0; j < sizeof(flips) / sizeof(*flips); ++j) {
            size_t at = flips[j];
            uint8_t bad = image[at] ^ 1;
            CHECK(fx_write(fd, &bad, 1, at));
            CHECK(fidx_verify_file(path) == FIDX_CORRUPT);
            CHECK(fidx_reader_open_ex(&r, path, source, "key", FIDX_OPEN_VERIFY) == FIDX_CORRUPT && !r);
            CHECK(fx_write(fd, image + at, 1, at));
        }
        /* Point the matching fingerprint beyond the posting extent. FAST
         * must reject the reference without relying on the trailer. */
        uint32_t bucket = fx3_bucket_index(fx_xxh64("present", 7, seed), FX3_MIN_BUCKETS);
        size_t ref = directory + bucket * FX4_BUCKET + 2 * FX3_SLOTS;
        uint8_t outside[4];
        fx_put32(outside, FX3_PAGE * 99);
        CHECK(fx_write(fd, outside, sizeof(outside), ref));
        CHECK(fidx_reader_open(&r, path, source, "key") == FIDX_OK);
        CHECK(lookup(r, 0, rows, FIDX_EQ, "present", &hit) == FIDX_CORRUPT && !hit.rows);
        const fidx_io io = {NULL, test_read_ranges, test_storage_release};
        fidx_block *block;
        if (i) {
            const fx_buf contents = {.p = image, .n = size};
            test_storage provider = {.image = &contents};
            CHECK(fidx_block_open_io_ex(&block, size, &io, &provider, source, FIDX_OPEN_VERIFY) == FIDX_OK);
            const uint8_t *map;
            size_t length;
            CHECK(fidx_block_page_map(block, &map, &length) == FIDX_UNAVAILABLE && !map && !length);
            fidx_block_close(block);
            CHECK(provider.releases == 1);
        }
        fidx_reader_close(r);
        CHECK(!ftruncate(fd, (off_t)(size - 1)));
        CHECK(fidx_reader_open(&r, path, source, "key") == FIDX_CORRUPT && !r);
        CHECK(!close(fd));
        free(image);
    }
}

static void write_file(const char *path, const uint8_t *bytes, size_t n)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0 && fx_write(fd, bytes, n, 0) && !close(fd));
}

static void legacy_bit_flips(const char *path, const char *bad)
{
    size_t n;
    uint8_t *bytes = entire_file(path, &n);
    size_t h = fx_u32(bytes + 8);
    CHECK(h < n);
    for (size_t at = 0; at < n; ++at) {
        bytes[at] ^= 1;
        write_file(bad, bytes, n);
        fidx_reader *r;
        fidx_status rc = fidx_reader_open(&r, bad, source, "domain");
        if (at < h) {
            CHECK(rc == FIDX_CORRUPT && !r);
        } else {
            CHECK(rc == FIDX_OK);
            fidx_rows out;
            CHECK(lookup(r, 0, 1024, FIDX_EQ, "bit-flips", &out) == FIDX_CORRUPT && !out.rows);
            fidx_reader_close(r);
        }
        bytes[at] ^= 1;
    }
    free(bytes);
}

static void legacy_wire(const char *path, const char *bad)
{
    const uint32_t rows = 1024;
    for (unsigned mode = FIDX_BITMAP_AUTO; mode <= FIDX_BITMAP_RAW; ++mode) {
        fidx_writer *w;
        CHECK(fidx_writer_open_hash(&w, path, source, "domain", "h(r)", FIDX_HASH_XXH64,
                                    seed, 1, &rows) == FIDX_OK);
        CHECK(fidx_writer_set_bitmap_mode(w, (fidx_bitmap_mode)mode) == FIDX_OK);
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        put(w, "bit-flips");
        for (uint32_t i = 1; i < rows; ++i) put(w, NULL);
        CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
        legacy_bit_flips(path, bad);
    }
}

static void tiered_flip_unit(int fd, const char *path, const uint8_t *gold,
                             size_t at, size_t n, uint32_t group, uint32_t rows,
                             const char *key)
{
    for (size_t i = at; i < at + n; ++i) {
        uint8_t changed = gold[i] ^ (uint8_t)(1u << ((seed + i) & 7));
        CHECK(fx_write(fd, &changed, 1, i));
        fidx_reader *r;
        fidx_status s = fidx_reader_open(&r, path, source, "domain");
        if (!at) CHECK(s == FIDX_CORRUPT && !r);
        else {
            CHECK(s == FIDX_OK);
            fidx_rows out;
            CHECK(lookup(r, group, rows, FIDX_EQ, key, &out) == FIDX_CORRUPT && !out.rows);
            fidx_reader_close(r);
        }
        CHECK(fx_write(fd, gold + i, 1, i));
    }
}

static void tiered_wire(const char *path, uint8_t version)
{
    fidx_status (*select_layout)(fidx_writer *) =
        version == FX_V4 ? fidx_writer_use_v4 : fidx_writer_use_v3;
    const uint32_t groups[] = {100, 24000, 1024, 1024};
    fidx_writer *w;
    CHECK(fidx_writer_open_hash(&w, path, source, "domain", "h(r)", FIDX_HASH_XXH64,
                                seed, 4, groups) == FIDX_OK);
    CHECK(select_layout(w) == FIDX_OK && select_layout(w) == FIDX_OK);
    CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_INVALID);
    CHECK(fidx_writer_skip(w) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_OK);
    CHECK(select_layout(w) == FIDX_INVALID);
    for (uint32_t i = 0; i < groups[1]; ++i) put(w, "many");
    CHECK(fidx_writer_end(w) == FIDX_OK);
    for (uint32_t g = 2; g < 4; ++g) {
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        for (uint32_t i = 0; i < groups[g]; ++i)
            put(w, g == 2 && i == 127 ? "one" : NULL);
        CHECK(fidx_writer_end(w) == FIDX_OK);
    }
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);

    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    fidx_rows out;
    CHECK(lookup(r, 0, groups[0], FIDX_EQ, "one", &out) == FIDX_UNAVAILABLE);
    CHECK(lookup(r, 3, groups[3], FIDX_EQ, "one", &out) == FIDX_OK && !out.count);
    CHECK(lookup(r, 2, groups[2], FIDX_EQ, "one", &out) == FIDX_OK && out.count == 1);
    CHECK(out.rows[0] == 127 && fidx_reader_io_stats(r).group_reads == 0);
    fidx_rows_free(&out);
    uint64_t before = fidx_reader_io_stats(r).bytes_read;
    CHECK(lookup(r, 1, groups[1], FIDX_EQ, "absent-key", &out) == FIDX_OK && !out.count);
    CHECK(fidx_reader_io_stats(r).bytes_read - before == FX3_FILTER);
    CHECK(lookup(r, 1, groups[1], FIDX_EQ, "many", &out) == FIDX_OK && out.count == groups[1]);
    for (uint32_t i = 0; i < out.count; ++i) CHECK(out.rows[i] == i);
    fidx_rows_free(&out);
    fidx_reader_close(r);

    size_t n;
    uint8_t *gold = entire_file(path, &n);
    size_t h = fx_u32(gold + 8);
    const uint8_t *desc = gold + FX_HEADER + 6 + 4 + 4 + FX3_ENTRY;
    uint32_t buckets = fx_u32(desc + 4), pages = fx_u32(desc + 8);
    CHECK(pages >= 2 && fx_u32(desc + 12) == 1 && fx_u32(desc + FX3_ENTRY + 12) == 1);
    size_t posts = h + fx_tier_size(version, FX_DIRECTORY, buckets);
    size_t filter = n - 2 * FX3_FILTER;
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0);
    tiered_flip_unit(fd, path, gold, 0, h, 1, groups[1], "many");
    tiered_flip_unit(fd, path, gold, filter, FX3_FILTER, 1, groups[1], "many");
    tiered_flip_unit(fd, path, gold, filter + FX3_FILTER, FX3_FILTER, 2, groups[2], "one");
    uint32_t b = fx3_bucket_index(fx_xxh64("many", 4, seed), buckets);
    fx_unit u = fx_tier_unit(version, FX_DIRECTORY, buckets, b);
    tiered_flip_unit(fd, path, gold, h + u.offset, u.size, 1, groups[1], "many");
    tiered_flip_unit(fd, path, gold, posts, (size_t)pages * FX3_PAGE, 1, groups[1], "many");

    uint8_t changed = gold[posts] ^ 1;
    CHECK(fx_write(fd, &changed, 1, posts) && !close(fd));
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    CHECK(lookup(r, 1, groups[1], FIDX_EQ, "absent-key", &out) == FIDX_OK && !out.count);
    CHECK(fidx_reader_io_stats(r).group_reads == 0);
    fidx_reader_close(r);
    free(gold);
}

static void compact_key(char key[32], uint32_t i)
{
    snprintf(key, 32, "packed-%" PRIu32, i);
}

static void compact_file(const char *path)
{
    const uint32_t rows = 3440;
    fidx_writer *w;
    CHECK(fidx_writer_open_hash(&w, path, source, "domain", "h(r)", FIDX_HASH_XXH64,
                                seed, 1, &rows) == FIDX_OK);
    CHECK(fidx_writer_use_v4(w) == FIDX_OK && fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < rows; ++i) {
        char key[32];
        compact_key(key, i);
        put(w, key);
    }
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
}

static void compact_wire(const char *path)
{
    const uint32_t rows = 3440;
    compact_file(path);
    size_t size;
    uint8_t *gold = entire_file(path, &size);
    size_t h = fx_u32(gold + 8);
    const uint8_t *desc = gold + FX_HEADER + 6 + 4 + 4;
    uint32_t buckets = fx_u32(desc + 4), blocks = fx_u32(desc + 12);
    CHECK(gold[4] == FX_V4 && buckets == 256 && blocks == 144 && !fx_u32(desc + 8));
    size_t filter = h + 6 * 4096 + 448;
    CHECK(size == filter + 4096 + 576);
    bool seen_dir[7] = {0}, seen_filter[2] = {0};
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0);
    for (uint32_t i = 0; i < rows; ++i) {
        char key[32];
        compact_key(key, i);
        uint64_t hash = fx_xxh64(key, strlen(key), seed);
        uint32_t a = fx3_bucket_index(hash, buckets) / 42;
        uint32_t b = fx3_filter_index(hash, blocks) / 127;
        if (!seen_dir[a]) {
            tiered_flip_unit(fd, path, gold, h + a * 4096, a == 6 ? 448 : 4096, 0, rows, key);
            seen_dir[a] = true;
        }
        if (!seen_filter[b]) {
            tiered_flip_unit(fd, path, gold, filter + b * 4096, b == 1 ? 576 : 4096, 0, rows, key);
            seen_filter[b] = true;
        }
    }
    for (size_t i = 0; i < 7; ++i) CHECK(seen_dir[i]);
    CHECK(seen_filter[0] && seen_filter[1]);
    /* Equal-length pages of different tiers cannot authenticate each other. */
    CHECK(fx_write(fd, gold + h, 4096, filter));
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    for (uint32_t i = 0; i < rows; ++i) {
        char key[32];
        compact_key(key, i);
        if (fx3_filter_index(fx_xxh64(key, strlen(key), seed), blocks) >= 127) continue;
        fidx_rows out;
        CHECK(lookup(r, 0, rows, FIDX_EQ, key, &out) == FIDX_CORRUPT && !out.rows);
        break;
    }
    fidx_reader_close(r);
    CHECK(!close(fd));
    free(gold);
}

static void tiered_candidates(const char *a, const char *b)
{
    const uint32_t rows = 65536;
    const char *keys[] = {"one-row", "", "127", "128", "129", "collides"};
    const uint32_t counts[] = {1, 2, 127, 128, 129, 2};
    uint64_t target = fx_xxh64(keys[5], strlen(keys[5]), seed);
    char other[32];
    bool collision = false;
    for (uint32_t i = 0; i < 4000000; ++i) {
        snprintf(other, sizeof(other), "fp-%" PRIu32, i);
        uint64_t h = fx_xxh64(other, strlen(other), seed);
        if (fx3_bucket_index(h, 4) == fx3_bucket_index(target, 4) &&
            fx3_fingerprint(h) == fx3_fingerprint(target)) {
            collision = true;
            break;
        }
    }
    CHECK(collision);
    fidx_writer *w;
    CHECK(fidx_writer_open_hash(&w, a, source, "domain", "h(r)", FIDX_HASH_XXH64,
                                seed, 1, &rows) == FIDX_OK);
    CHECK(fidx_writer_use_v3(w) == FIDX_OK && fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < rows; ++i) {
        uint32_t lane = i % 127, ordinal = i / 127;
        put(w, lane < 6 && ordinal < counts[lane] ? keys[lane] : i == 7 ? other : NULL);
    }
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    CHECK(fidx_writer_open(&w, b, source, "second", "h(r)", seed, 1, &rows) == FIDX_OK);
    CHECK(fidx_writer_begin(w) == FIDX_OK);
    for (uint32_t i = 0; i < rows; ++i) put(w, i == 128 * 127 + 4 ? "last" : NULL);
    CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);

    fidx_reader *r, *legacy;
    CHECK(fidx_reader_open(&r, a, source, "domain") == FIDX_OK);
    CHECK(fidx_reader_open(&legacy, b, source, "second") == FIDX_OK);
    fidx_rows out;
    for (uint32_t lane = 0; lane < 5; ++lane) {
        CHECK(lookup(r, 0, rows, FIDX_EQ, keys[lane], &out) == FIDX_OK && out.count == counts[lane]);
        for (uint32_t i = 0; i < out.count; ++i) CHECK(out.rows[i] == i * 127 + lane);
        fidx_rows_free(&out);
    }
    CHECK(lookup(r, 0, rows, FIDX_EQ, keys[5], &out) == FIDX_UNAVAILABLE && !out.rows);
    CHECK(lookup(r, 0, rows, FIDX_EQ, other, &out) == FIDX_UNAVAILABLE && !out.rows);
    fidx_term terms[] = {{r, FIDX_EQ, "129", 3}, {legacy, FIDX_EQ, "last", 4}};
    CHECK(fidx_and(0, rows, terms, 2, &out) == FIDX_OK && out.count == 1);
    CHECK(out.rows[0] == 128 * 127 + 4);
    fidx_rows_free(&out);
    fidx_reader_close(legacy);
    fidx_reader_close(r);
}

static bool merge_row(unsigned group, bool right, uint32_t row)
{
    switch (group) {
    case 0: return right ? row % 4 == 1 || row % 2048 == 0 :
                   row % 2048 == 0 || (row % 4 == 0 && row % 2048 >= 256);
    case 1: return right ? row % 37 != 0 : row % 757 == 0;
    case 2: return right ? row % 4 == 1 : row % 4 == 0;
    case 3: return right ? row % 3 == 0 : row % 617 == 0;
    default: return right ? row == 2 || row == 3 || row == 33 : row == 1 || row == 3 || row == 34;
    }
}

static void frame_merge_dst(const char *a, const char *b)
{
    enum { groups = 5 };
    const uint32_t rows[groups] = {65536, 65536, 65536, 65536, 1024};
    const char *names[] = {"left", "right"};
    fidx_reader *readers[2];
    for (unsigned side = 0; side < 2; ++side) {
        fidx_writer *w;
        const char *path = side ? b : a;
        CHECK(fidx_writer_open(&w, path, source, names[side], "h(r)", seed, groups, rows) == FIDX_OK);
        CHECK(fidx_writer_use_v4(w) == FIDX_OK);
        for (unsigned g = 0; g < groups; ++g) {
            CHECK(fidx_writer_begin(w) == FIDX_OK);
            for (uint32_t row = 0; row < rows[g]; ++row)
                put(w, merge_row(g, side != 0, row) ? "k" : NULL);
            CHECK(fidx_writer_end(w) == FIDX_OK);
        }
        CHECK(fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
        CHECK(fidx_reader_open(&readers[side], path, source, names[side]) == FIDX_OK);
    }
    const fidx_term terms[] = {{readers[0], FIDX_EQ, "k", 1}, {readers[1], FIDX_EQ, "k", 1}};
    fidx_scratch *scratch;
    CHECK(fidx_scratch_open(&scratch) == FIDX_OK);
    CHECK(fidx_scratch_reserve(scratch, rows[0], 2) == FIDX_OK);
    for (unsigned g = 0; g < groups; ++g) {
        fidx_rows got;
        uint32_t count = 0;
        for (uint32_t row = 0; row < rows[g]; ++row)
            count += merge_row(g, false, row) && merge_row(g, true, row);
        fidx_status s = fidx_and_into(g, rows[g], terms, 2, scratch, &got);
        if (1000 * count > rows[g]) {
            CHECK(s == FIDX_UNAVAILABLE && !got.rows);
            continue;
        }
        CHECK(s == FIDX_OK && got.count == count);
        uint32_t at = 0;
        for (uint32_t row = 0; row < rows[g]; ++row)
            if (merge_row(g, false, row) && merge_row(g, true, row)) CHECK(got.rows[at++] == row);
    }
    /* The first page still probes successfully. A later page needed to
     * follow the skewed posting's frame links must also pass its CRC. */
    size_t bytes;
    uint8_t *image = entire_file(b, &bytes);
    const uint8_t *entry = image + FX_HEADER + strlen(names[1]) + 4 + strlen("h(r)");
    uint64_t second_group_posts = fx_u32(image + 8) +
        fx_tier_size(FX_V4, FX_DIRECTORY, fx_u32(entry + 4)) +
        (uint64_t)fx_u32(entry + 8) * FX3_PAGE +
        fx_tier_size(FX_V4, FX_DIRECTORY, fx_u32(entry + FX3_ENTRY + 4));
    CHECK(fx_u32(entry + FX3_ENTRY + 8) > 1);
    uint64_t offset = second_group_posts + FX3_PAGE + random64() % FX3_PAGE;
    CHECK(offset < bytes);
    fidx_reader_close(readers[1]);
    int fd = open(b, O_RDWR);
    CHECK(fd >= 0);
    uint8_t corrupt = image[offset] ^ 1;
    CHECK(pwrite(fd, &corrupt, 1, (off_t)offset) == 1 && !close(fd));
    CHECK(fidx_reader_open(&readers[1], b, source, names[1]) == FIDX_OK);
    fidx_term corrupt_terms[] = {terms[0], {readers[1], FIDX_EQ, "k", 1}};
    fidx_rows rejected;
    CHECK(fidx_and_into(1, rows[1], corrupt_terms, 2, scratch, &rejected) == FIDX_CORRUPT &&
          !rejected.rows);
    free(image);
    fidx_scratch_close(scratch);
    for (unsigned side = 0; side < 2; ++side) fidx_reader_close(readers[side]);
}

static void adaptive(const char *path)
{
    const uint32_t n = 1024, rows[] = {n, n, n};
    fidx_writer *w;
    CHECK(fidx_writer_open(&w, path, source, "domain", "h(r)", seed, 3, rows) == FIDX_OK);
    CHECK(fidx_writer_set_bitmap_mode(w, (fidx_bitmap_mode)2) == FIDX_INVALID);
    CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_OK);
    CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_AUTO) == FIDX_OK);
    for (uint32_t g = 0; g < 3; ++g) {
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_INVALID);
        for (uint32_t row = 0; row < n; ++row) {
            char key[32];
            snprintf(key, sizeof(key), "layout-%" PRIu32, row);
            put(w, g == 1 || (g == 0 && row < 2) ? key : NULL);
        }
        CHECK(fidx_writer_end(w) == FIDX_OK);
    }
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);

    size_t bytes;
    uint8_t *image = entire_file(path, &bytes);
    uint32_t start = fx_u32(image + 8);
    CHECK(image[4] == FX_V2 && image[25] == FX_REP_TAGGED);
    const uint8_t *p = image + FX_HEADER + strlen("domain") + 4 + strlen("h(r)") + 12;
    uint32_t sizes[3], at = start;
    for (uint32_t g = 0; g < 3; ++g) {
        CHECK(fx_getvar(&p, image + start - FX_CRC, &sizes[g]));
        uint32_t tag = g == 1 ? FX_GROUP_RAW : FX_GROUP_ROARING;
        CHECK(fx_u32(image + at + 12) == (g | (tag << FX_GROUP_TAG_SHIFT)));
        at += sizes[g];
    }
    CHECK(at == bytes && sizes[2] == FX_GROUP_HEADER + 8 + FX_CRC);
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    fidx_rows hit;
    for (uint32_t g = 0; g < 3; ++g) {
        CHECK(lookup(r, g, n, FIDX_EQ, "layout-0", &hit) == FIDX_OK);
        CHECK(g == 2 ? hit.count == 0 : contains(&hit, 0));
        fidx_rows_free(&hit);
    }
    fidx_reader_close(r);

    uint8_t *group = image + start;
    uint32_t crc = fx_version_identity(fx_identity(source, "domain", "h(r)", FIDX_HASH_FNV_MIX, seed),
                                       FX_V2);
    for (unsigned fault = 0; fault < 4; ++fault) {
        uint32_t field[] = {12, FX_GROUP_HEADER, FX_GROUP_HEADER + 4, FX_GROUP_HEADER + 12};
        uint32_t value[] = {UINT32_C(0xf0000000), 12347, UINT32_MAX, 17};
        uint32_t saved = fx_u32(group + field[fault]);
        fx_put32(group + field[fault], value[fault]);
        fx_put32(group + sizes[0] - FX_CRC, fx_crc_extend(crc, group, sizes[0] - FX_CRC));
        write_file(path, image, bytes);
        CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
        CHECK(lookup(r, 0, n, FIDX_EQ, "layout-0", &hit) == FIDX_CORRUPT && !hit.rows);
        fidx_reader_close(r);
        fx_put32(group + field[fault], saved);
    }
    free(image);
}

static void roaring_containers(void)
{
    const uint32_t slots = 131080, cards[] = {4097, 1, 0};
    uint32_t *counts = calloc(slots, sizeof(*counts));
    uint8_t *bitmap = calloc(slots / 8, 1);
    CHECK(counts && bitmap);
    for (uint32_t i = 0; i < cards[0]; ++i) counts[2 * i] = 1;
    counts[131071] = 1;
    size_t size = fx_roar_size(cards, 3);
    CHECK(size == 8218);
    uint8_t *wire = malloc(size);
    CHECK(wire);
    fx_roar_encode(wire, counts, slots, cards, 3);
    CHECK(fx_roar_decode(wire, size, slots, 4098, bitmap));
    for (uint32_t i = 0; i < slots; ++i)
        CHECK(((bitmap[i / 8] >> (i % 8)) & 1) == (counts[i] != 0));
    CHECK(!fx_roar_decode(wire, size - 1, slots, 4098, bitmap));
    CHECK(!fx_roar_decode(wire, size, slots, 4097, bitmap));
    CHECK(!fx_roar_decode(wire, size, 65544, 4098, bitmap)); /* Array outside slot domain. */
    wire[12] = 0; /* Duplicate container key. */
    CHECK(!fx_roar_decode(wire, size, slots, 4098, bitmap));
    wire[12] = 1;
    wire[24] ^= 1; /* Bitmap cardinality no longer matches its descriptor. */
    CHECK(!fx_roar_decode(wire, size, slots, 4098, bitmap));
    const uint32_t tail_cards[] = {0, 4097};
    size_t tail_size = fx_roar_size(tail_cards, 2);
    memset(wire, 0, size);
    fx_put32(wire, 12346);
    fx_put32(wire + 4, 1);
    wire[8] = 1;
    wire[11] = 16;
    fx_put32(wire + 12, 16);
    memset(wire + 16, 255, 512);
    wire[tail_size - 1] = 128; /* Cardinality is right, but one bit is out of bounds. */
    CHECK(!fx_roar_decode(wire, tail_size, 65536 + 4104, 4097, bitmap));
    free(wire);
    free(bitmap);
    free(counts);
}

static void entropy_profile(void)
{
    const fidx_key_view keys[] = {{"a0", 2}, {"a0", 2}, {"a1", 2}, {"b2", 2}, {"", 0}, {NULL, 0}};
    const char *pipes[] = {"h(sub(r,0,1))", "h(r)", "h(sub(r,-1,1))", "h(sub(r,-1,1))",
                           "h(sub(r,99,1))"};
    fidx_pipeline_stats stats[5];
    size_t best;
    CHECK(fidx_profile_pipelines(keys, 6, 1024, FIDX_HASH_XXH64, seed, pipes, 5, stats, &best) == FIDX_OK);
    CHECK(best == 2 && stats[2].nonnull == 5 && stats[2].distinct == 4);
    CHECK(stats[1].conditional_bits == 0 && stats[2].conditional_bits == 0);
    CHECK(stats[0].conditional_bits > .55 && stats[0].conditional_bits < .56);
    CHECK(stats[0].mean_equal_candidates == 2.2 && stats[2].mean_equal_candidates == 1.4);
    CHECK(stats[1].mean_bytes == 1.6 && stats[2].mean_bytes == .8 && stats[4].entropy_bits == 0);
    CHECK(stats[4].occupied_slots == 1 && stats[4].largest_slot == 5 &&
          stats[4].mean_slot_candidates == 5 && stats[4].omitted_rows == 0);
    CHECK(fidx_profile_pipelines(keys, 6, 6, FIDX_HASH_FNV_MIX, seed, pipes, 5, stats, &best) == FIDX_OK);
    CHECK(stats[4].omitted_rows == 5);
    CHECK(fidx_profile_pipelines(keys + 5, 1, 1024, FIDX_HASH_XXH64, seed, pipes, 5, stats, &best)
          == FIDX_UNAVAILABLE && best == SIZE_MAX && !stats[4].nonnull);
    const fidx_key_view invalid = {NULL, 1};
    CHECK(fidx_profile_pipelines(&invalid, 1, 1024, FIDX_HASH_XXH64, seed, pipes, 5, stats, &best)
          == FIDX_INVALID);
    const char *bad[] = {"h(sub(r,0,0))"};
    CHECK(fidx_profile_pipelines(keys, 6, 1024, FIDX_HASH_XXH64, seed, bad, 1, stats, &best)
          == FIDX_INVALID);
}

static void corruption(const char *good, const char *bad)
{
    size_t n;
    uint8_t *bytes = entire_file(good, &n);
    fidx_reader *r;
    for (unsigned i = 0; i < 36; ++i) {
        write_file(bad, bytes, (size_t)(random64() % n));
        CHECK(fidx_reader_open(&r, bad, source, "domain") == FIDX_CORRUPT && !r);
    }
    uint32_t start = fx_u32(bytes + 8);
    size_t directory = FX_HEADER + strlen("domain") + 4 + strlen("h(r)") + 6 * 4;
    const uint8_t *p = bytes + directory;
    uint32_t size;
    CHECK(fx_getvar(&p, bytes + start, &size) && size == 0);
    CHECK(fx_getvar(&p, bytes + start, &size) && size > 0);
    uint32_t rank = start + FX_GROUP_HEADER + fx_slots(2000) / 8;
    uint32_t checkpoints = rank + fx_ceil(fx_slots(2000), FX_RANK) * 4 + fx_u32(bytes + start + 4);
    uint32_t post = checkpoints + 8;
    const uint32_t offsets[] = {rank, checkpoints, post};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(*offsets); ++i) {
        uint32_t at = offsets[i], end = start + size - FX_CRC;
        uint8_t saved = bytes[at];
        bytes[at] = i == 2 ? 0 : (uint8_t)(saved ^ 1);
        fx_put32(bytes + end, fx_crc_extend(fx_identity(source, "domain", "h(r)", FIDX_HASH_FNV_MIX, seed),
                                           bytes + start, size - FX_CRC));
        write_file(bad, bytes, n);
        CHECK(fidx_reader_open(&r, bad, source, "domain") == FIDX_OK);
        fidx_rows hit;
        CHECK(lookup(r, 1, 2000, FIDX_EQ, "any", &hit) == FIDX_CORRUPT && !hit.rows);
        fidx_term term = {r, FIDX_EQ, "any", 3};
        CHECK(fidx_and(1, 2000, &term, 1, &hit) == FIDX_UNAVAILABLE);
        fidx_reader_close(r);
        bytes[at] = saved;
    }
    free(bytes);
}

static void displaced_groups(const char *path, const char *peer)
{
    const uint32_t rows[] = {1024, 1024};
    const char *names[] = {"domain", "uri"}, *paths[] = {path, peer};
    for (unsigned file = 0; file < 2; ++file) {
        fidx_writer *w;
        CHECK(fidx_writer_open(&w, paths[file], source, names[file], "h(r)", seed, 2, rows) == FIDX_OK);
        for (unsigned g = 0; g < 2; ++g) {
            CHECK(fidx_writer_begin(w) == FIDX_OK);
            put(w, g == 0 ? "a" : "b");
            for (uint32_t i = 1; i < rows[g]; ++i) put(w, NULL);
            CHECK(fidx_writer_end(w) == FIDX_OK);
        }
        CHECK(fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
    }
    size_t n, m;
    uint8_t *bytes = entire_file(path, &n), *other = entire_file(peer, &m);
    uint32_t a = fx_u32(bytes + 8), b = fx_u32(other + 8);
    size_t group_size = (n - a) / 2;
    CHECK(group_size && group_size * 2 == n - a && n - a == m - b);
    uint8_t *first = malloc(group_size);
    CHECK(first);
    memcpy(first, bytes + a, group_size);
    memcpy(bytes + a, bytes + a + group_size, group_size);
    memcpy(bytes + a + group_size, first, group_size);
    write_file(path, bytes, n);
    fidx_reader *r;
    fidx_rows hit;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    CHECK(lookup(r, 0, 1024, FIDX_EQ, "a", &hit) == FIDX_CORRUPT && !hit.rows);
    CHECK(lookup(r, 1, 1024, FIDX_EQ, "b", &hit) == FIDX_CORRUPT && !hit.rows);
    fidx_reader_close(r);
    memcpy(other + b, first, group_size); /* Valid CRC for another column. */
    write_file(peer, other, m);
    CHECK(fidx_reader_open(&r, peer, source, "uri") == FIDX_OK);
    CHECK(lookup(r, 0, 1024, FIDX_EQ, "a", &hit) == FIDX_CORRUPT && !hit.rows);
    fidx_reader_close(r);
    free(first);
    free(bytes);
    free(other);
}

static void pinned_directory(const char *dir)
{
    int cwd = open(".", O_RDONLY | O_DIRECTORY);
    CHECK(cwd >= 0 && !chdir(dir));
    fidx_writer *w;
    CHECK(fidx_writer_open(&w, "pinned", source, "domain", "h(r)", seed, 0, NULL) == FIDX_OK);
    CHECK(!fchdir(cwd) && !close(cwd));
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    fidx_writer_close(w);
    char path[128];
    snprintf(path, sizeof(path), "%s/pinned", dir);
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, path, source, "domain") == FIDX_OK);
    fidx_reader_close(r);
}

static void changed_hash(const char *good, const char *bad)
{
    size_t n;
    uint8_t *bytes = entire_file(good, &n);
    uint32_t header = fx_u32(bytes + 8);
    CHECK(bytes[24] == FIDX_HASH_XXH64);
    bytes[24] = FIDX_HASH_XXH3_64; /* This identifier is valid only in v3. */
    fx_put32(bytes + header - FX_CRC, fx_crc(bytes, header - FX_CRC));
    write_file(bad, bytes, n);
    fidx_reader *r;
    CHECK(fidx_reader_open(&r, bad, source, "uri") == FIDX_CORRUPT && !r);
    bytes[24] = FIDX_HASH_FNV_MIX;
    fx_put32(bytes + header - FX_CRC, fx_crc(bytes, header - FX_CRC));
    write_file(bad, bytes, n);
    CHECK(fidx_reader_open(&r, bad, source, "uri") == FIDX_OK);
    fidx_rows hit;
    CHECK(lookup(r, 0, 4096, FIDX_EQ, "probe", &hit) == FIDX_CORRUPT && !hit.rows);
    fidx_reader_close(r);
    free(bytes);
}

static void interrupted(const char *path)
{
    size_t n;
    uint8_t *old = entire_file(path, &n);
    int ready[2];
    CHECK(!pipe(ready));
    pid_t child = fork();
    CHECK(child >= 0);
    if (!child) {
        close(ready[0]);
        const uint32_t rows = 1024;
        fidx_writer *w;
        CHECK(fidx_writer_open(&w, path, other_source, "domain", "h(r)", 1, 1, &rows) == FIDX_OK);
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        for (uint32_t i = 0; i < rows; ++i) put(w, i == 0 ? "changed" : NULL);
        CHECK(fidx_writer_end(w) == FIDX_OK);
        CHECK(write(ready[1], "x", 1) == 1);
        for (;;) pause();
    }
    close(ready[1]);
    char wake;
    ssize_t got;
    do got = read(ready[0], &wake, 1); while (got < 0 && errno == EINTR);
    CHECK(got == 1 && !kill(child, SIGKILL));
    close(ready[0]);
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    size_t after_size;
    uint8_t *after = entire_file(path, &after_size);
    CHECK(n == after_size && !memcmp(old, after, n));
    free(after);
    free(old);
}

static void clean(const char *dir)
{
    DIR *d = opendir(dir);
    CHECK(d);
    struct dirent *ent;
    while ((ent = readdir(d))) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char path[512];
        CHECK(snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name) > 0);
        CHECK(!unlink(path));
    }
    CHECK(!closedir(d) && !rmdir(dir));
}

static uint32_t crc_reference(uint32_t crc, const uint8_t *p, size_t n)
{
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1) ? UINT32_C(0xedb88320) : 0);
    }
    return ~crc;
}

static void crc_vectors(void)
{
    uint8_t bytes[4112];
    for (size_t i = 0; i < sizeof(bytes); ++i) bytes[i] = (uint8_t)random64();
    CHECK(fx_crc((const uint8_t *)"123456789", 9) == UINT32_C(0xcbf43926));
    CHECK(fx_crc32c(0, (const uint8_t *)"123456789", 9) == UINT32_C(0xe3069283));
    CHECK(fx_crc_extend(UINT32_C(0x07e0), NULL, 0) == UINT32_C(0x07e0));
    for (unsigned offset = 0; offset < 8; ++offset) {
        for (size_t n = 0; n < 40; ++n) {
            uint32_t prefix = (uint32_t)random64();
            CHECK(fx_crc_extend(prefix, bytes + offset, n) == crc_reference(prefix, bytes + offset, n));
        }
        const uint8_t *p = bytes + offset;
        uint32_t expected = crc_reference(0, p, 4097);
        for (size_t split = 0; split < 16; ++split)
            CHECK(fx_crc_extend(fx_crc(p, split), p + split, 4097 - split) == expected);
        for (size_t n = 3069; n <= 3075; ++n) {
            uint32_t prefix = (uint32_t)random64();
            uint32_t castagnoli = fx_crc32c_scalar(prefix, p, n);
            CHECK(fx_crc32c(prefix, p, n) == castagnoli);
            CHECK(fx_crc32c(fx_crc32c(prefix, p, 7), p + 7, n - 7) == castagnoli);
        }
        CHECK(fx_crc32c(97, p, 4097) == fx_crc32c_scalar(97, p, 4097));
    }
}

static void xxh3_vectors(void)
{
    /* xxHash 0.8.4 XXH3_64bits_withSeed, exercised across all length paths. */
    static const struct { size_t size; uint64_t plain, seeded; } vectors[] = {
        {0, UINT64_C(0x2d06800538d394c2), UINT64_C(0xe2bda2b8c0a330da)},
        {1, UINT64_C(0xdd9adf665c968614), UINT64_C(0x993ab95ee95655db)},
        {3, UINT64_C(0xd48ea69323cfdba9), UINT64_C(0x33cc17db649b8e6a)},
        {4, UINT64_C(0x2c710c573fbdedc1), UINT64_C(0xc686c993b64c3b65)},
        {8, UINT64_C(0xe6b2003e900d4525), UINT64_C(0xf4ec87da1381182e)},
        {9, UINT64_C(0x76681a81bdd0456a), UINT64_C(0x4f72a73259fd49ad)},
        {16, UINT64_C(0x7c008721b0609ba4), UINT64_C(0x8df5e070a2dff73f)},
        {17, UINT64_C(0x2dc4c278c95de62f), UINT64_C(0x3a26a0fa333895ba)},
        {32, UINT64_C(0xf0ce15765848e6d9), UINT64_C(0xb7287aa8935b664b)},
        {33, UINT64_C(0x5fc46474239c3a2d), UINT64_C(0x2e7cc62016d15d65)},
        {64, UINT64_C(0x0c743fd8c94a17fe), UINT64_C(0x519b300ef0f9dc36)},
        {65, UINT64_C(0x2ee45e3847d26555), UINT64_C(0x5ab7b10e87dc508c)},
        {96, UINT64_C(0xd205a86cd0337fcb), UINT64_C(0x90ea820c75c6112e)},
        {97, UINT64_C(0x180fd791653c4569), UINT64_C(0x5dee44f9e4a01b10)},
        {128, UINT64_C(0xfa6b35a0fef6a014), UINT64_C(0xfdc79cfddad6fcee)},
        {129, UINT64_C(0xae0ec6636ca32f5f), UINT64_C(0x1f382fdb93146226)},
        {240, UINT64_C(0x054e2a5ed1b56b21), UINT64_C(0xc6865614d3dcb9b3)},
        {241, UINT64_C(0x7e7c388d96166831), UINT64_C(0x96f1f1b41f207ba7)},
        {1024, UINT64_C(0x64d971e55b0d00ed), UINT64_C(0xb3f97143b81527c3)},
        {1025, UINT64_C(0x221050ef82381dc5), UINT64_C(0x2163fd5c9ffe8fea)},
        {4097, UINT64_C(0x4c1f46ef28856de8), UINT64_C(0x709dc3a367bb78db)},
    };
    uint8_t storage[4098], *p = storage + 1;
    for (size_t i = 0; i < sizeof(storage) - 1; ++i) p[i] = (uint8_t)(i * 73 + 19);
    for (size_t i = 0; i < sizeof(vectors) / sizeof(*vectors); ++i) {
        CHECK(fx_xxh3(p, vectors[i].size, 0) == vectors[i].plain);
        CHECK(fx_xxh3(p, vectors[i].size, UINT64_C(0xfedcba9876543210)) == vectors[i].seeded);
    }
}

static void radix_vectors(void)
{
    enum { N = 2048 };
    fx3_pair a[N], scratch[N];
    for (unsigned pattern = 0; pattern < 4; ++pattern) {
        for (uint32_t i = 0; i < N; ++i) {
            uint64_t h = random64();
            if (pattern == 1) h &= 0xff;
            if (pattern == 2) h = 42;
            if (pattern == 3) h &= UINT64_C(0xffff000000000000);
            a[i] = (fx3_pair){h, i};
        }
        fx3_sort_pairs(a, scratch, N);
        bool seen[N] = {false};
        for (uint32_t i = 0; i < N; ++i) {
            CHECK(a[i].row < N && !seen[a[i].row]);
            seen[a[i].row] = true;
            if (i) CHECK(a[i - 1].hash < a[i].hash ||
                         (a[i - 1].hash == a[i].hash && a[i - 1].row < a[i].row));
        }
    }
}

static void stage4_files(const char *dir)
{
    enum { N = 8192, LONG = 271 };
    char package[4096], serial[4096], parallel[4096], peer[4096];
    CHECK((size_t)snprintf(package, sizeof(package), "%s/arch.fidb", dir) < sizeof(package));
    CHECK((size_t)snprintf(serial, sizeof(serial), "%s/arch-xxh3.fidx", dir) < sizeof(serial));
    CHECK((size_t)snprintf(parallel, sizeof(parallel), "%s/arch-group.fidx", dir) < sizeof(parallel));
    CHECK((size_t)snprintf(peer, sizeof(peer), "%s/arch-xxh64.fidx", dir) < sizeof(peer));
    uint8_t *data = malloc((size_t)N * LONG);
    CHECK(data);
    int32_t offsets[N + 1];
    int64_t wide[N + 1];
    uint8_t valid[N / 8];
    memset(valid, 0x7f, sizeof(valid));
    uint32_t end = 0;
    for (uint32_t i = 0; i < N; ++i) {
        offsets[i] = (int32_t)end;
        wide[i] = end;
        size_t n = i % 4 == 1 ? LONG : 3;
        memset(data + end, i % 4 == 0 ? 'a' : 'b', n);
        if (n == LONG) fx_put32(data + end, i);
        end += (uint32_t)n;
    }
    offsets[N] = (int32_t)end;
    wide[N] = end;
    const uint32_t rows[] = {N, 12, N};
    fidx_writer *w, *other, *ordered;
    CHECK(fidx_writer_open_hash(&w, parallel, source, "z", "h(r)", FIDX_HASH_XXH3_64,
                                seed, 3, rows) == FIDX_OK);
    CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_INVALID);
    CHECK(fidx_writer_open_hash(&ordered, serial, source, "z", "h(r)", FIDX_HASH_XXH3_64,
                                seed, 3, rows) == FIDX_OK);
    CHECK(fidx_writer_open_hash(&other, peer, source, "a", "h(sub(r,0,3))", FIDX_HASH_XXH64,
                                seed, 3, rows) == FIDX_OK);
    CHECK(fidx_writer_use_v3(other) == FIDX_OK);
    fidx_binary_batch batches[] = {
        {N / 2, offsets, sizeof(offsets), 4, data, end, valid, sizeof(valid), 0},
        {N / 2, wide, sizeof(wide), 8, data, end, valid, sizeof(valid), N / 2}
    };
    fidx_built_group *first, *last, *none;
    CHECK(fidx_build_group(w, 0, batches, 2, NULL) == FIDX_INVALID);
    CHECK(fidx_build_group(w, 1, batches, 2, &none) == FIDX_INVALID && !none);
    CHECK(fidx_build_group(w, 0, batches, 1, &none) == FIDX_INVALID && !none);
    CHECK(fidx_build_group(w, 0, batches, 2, &first) == FIDX_OK);
    CHECK(fidx_build_group(w, 2, batches, 2, &last) == FIDX_OK);
    CHECK(fidx_writer_append_group(w, last) == FIDX_INVALID);
    CHECK(fidx_writer_append_group(ordered, first) == FIDX_INVALID);
    CHECK(fidx_writer_append_group(w, first) == FIDX_OK);
    CHECK(fidx_writer_skip(w) == FIDX_OK);
    CHECK(fidx_writer_append_group(w, last) == FIDX_OK);
    CHECK(fidx_writer_append_group(w, NULL) == FIDX_INVALID);
    fidx_built_group_free(first);
    fidx_built_group_free(last);
    fidx_built_group_free(NULL);
    CHECK(fidx_block_commit(package, (fidx_writer *[]){w, other}, 2) == FIDX_INVALID);
    CHECK(fidx_block_commit(package, (fidx_writer *[]){w, w}, 2) == FIDX_INVALID);
    fidx_writer *streamed[] = {ordered, other};
    for (size_t c = 0; c < 2; ++c) {
        for (unsigned g = 0; g < 3; ++g) {
            if (g == 1) CHECK(fidx_writer_skip(streamed[c]) == FIDX_OK);
            else {
                CHECK(fidx_writer_begin(streamed[c]) == FIDX_OK);
                CHECK(fidx_writer_batch(streamed[c], N, offsets, sizeof(offsets), 4, data, end,
                                         valid, sizeof(valid), 0) == FIDX_OK);
                CHECK(fidx_writer_end(streamed[c]) == FIDX_OK);
            }
        }
    }
    CHECK(fidx_block_commit(package, (fidx_writer *[]){w, other}, 2) == FIDX_OK);
    CHECK(fidx_writer_commit(w) == FIDX_OK);
    CHECK(fidx_writer_commit(ordered) == FIDX_OK);
    CHECK(fidx_writer_commit(other) == FIDX_OK);
    fidx_writer_close(w);
    fidx_writer_close(ordered);
    fidx_writer_close(other);
    size_t a, b;
    uint8_t *x = entire_file(serial, &a), *y = entire_file(parallel, &b);
    CHECK(a == b && !memcmp(x, y, a));
    free(x);
    free(y);
    fidx_block *block;
    fidx_reader *r;
    fidx_rows found;
    CHECK(fidx_block_open(&block, package, source) == FIDX_OK);
    CHECK(fidx_block_column(block, "z", &r) == FIDX_OK);
    fidx_block_close(block);
    CHECK(fidx_lookup(r, 0, N, FIDX_EQ, data + 3, LONG, &found) == FIDX_OK && contains(&found, 1));
    fidx_rows_free(&found);
    CHECK(lookup(r, 2, N, FIDX_EQ, "aaa", &found) == FIDX_OK && found.count == N / 4);
    fidx_rows_free(&found);
    fidx_reader_close(r);
    free(data);
    for (unsigned version = 1; version <= 2; ++version) {
        char legacy[4096];
        CHECK((size_t)snprintf(legacy, sizeof(legacy), "%s/arch-v%u.fidx", dir, version) < sizeof(legacy));
        CHECK(fidx_writer_open(&w, legacy, source, "v", "h(r)", seed, 1, rows) == FIDX_OK);
        if (version == 1) CHECK(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_OK);
        CHECK(fidx_writer_begin(w) == FIDX_OK);
        for (unsigned i = 0; i < N; ++i) put(w, i % 23 ? NULL : "compatibility");
        CHECK(fidx_writer_end(w) == FIDX_OK && fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
    }
}

static void slot_vectors(void)
{
    for (uint32_t i = 1; i <= 4096; ++i) {
        uint32_t rows = i <= 1024 ? i : 1 + (uint32_t)(random64() % FIDX_MAX_ROWS);
        fx_slot_map map = fx_slot_map_for(rows);
        const uint64_t hashes[] = {0, map.slots - 1, map.slots, map.slots + 1,
                                   UINT64_MAX, UINT64_MAX - map.slots, random64()};
        for (size_t j = 0; j < sizeof(hashes) / sizeof(*hashes); ++j)
            CHECK(fx_slot(hashes[j], map) == hashes[j] % map.slots);
    }
}

int main(int argc, char **argv)
{
    char *end;
    CHECK(argc == 2 || argc == 3);
    errno = 0;
    seed = strtoull(argv[1], &end, 10);
    CHECK(*argv[1] && !*end && !errno);
    state = seed;
    if (argc == 3) {
        stage4_files(argv[2]);
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/compact", argv[2]);
        CHECK(n > 0 && (size_t)n < sizeof(path));
        compact_file(path);
        return 0;
    }
    crc_vectors();
    slot_vectors();
    xxh3_vectors();
    radix_vectors();
    state = seed; /* Keep the established row and corruption sequences. */
    CHECK(fx_xxh64("", 0, 0) == UINT64_C(0xef46db3751d8e999));
    CHECK(fx_xxh64("abc", 3, 0) == UINT64_C(0x44bc2cf5ad770999));
    uint8_t long_key[80];
    for (uint8_t i = 0; i < sizeof(long_key); ++i) long_key[i] = i;
    CHECK(fx_xxh64(long_key, sizeof(long_key), 1729) == UINT64_C(0xff37994ffa9c9634));
    fx_pipeline p;
    CHECK(fx_parse("h(sub(r,-8,8))", &p));
    CHECK(fx_hash("x", 1, p, FIDX_HASH_FNV_MIX, seed) ==
          fx_hash("x", 1, (fx_pipeline){0}, FIDX_HASH_FNV_MIX, seed));
    CHECK(fx_hash("12345678", 8, p, FIDX_HASH_XXH64, seed) ==
          fx_hash("x12345678", 9, p, FIDX_HASH_XXH64, seed));
    CHECK(!fx_supports(p, FIDX_PREFIX, 50));
    CHECK(!fx_parse("h(sub(r,0,0))", &p) && !fx_parse("h(sub(r,-2147483648,8))", &p));
    CHECK(fx_slots(1024) == 1128 && fx_slots(1048576) == 1153440);
    char dir[] = "fidx-dst-XXXXXX";
    CHECK(mkdtemp(dir));
    stage4_files(dir);
    char base[128], alt[128], bad[128];
    snprintf(base, sizeof(base), "%s/base", dir);
    snprintf(alt, sizeof(alt), "%s/alt", dir);
    snprintf(bad, sizeof(bad), "%s/bad", dir);
    roaring_containers();
    entropy_profile();
    legacy_wire(base, bad);
    tiered_wire(bad, FX_V3);
    tiered_wire(bad, FX_V4);
    compact_wire(bad);
    tiered_candidates(base, alt);
    frame_merge_dst(base, alt);
    adaptive(bad);
    negative_cache(bad);
    block_package(base, alt, bad, FX_V2);
    block_package(base, alt, bad, FX_V3);
    block_package(base, alt, bad, FX_V4);
    fast_wire(base, bad, alt, FX_V5);
    fast_wire(base, bad, alt, FX_V6);
    fidx_reader_close(boundaries(base));
    sliced(alt, FIDX_HASH_FNV_MIX);
    sliced(alt, FIDX_HASH_XXH64);
    changed_hash(alt, bad);
    intersection(alt, bad);
    corruption(base, bad);
    displaced_groups(alt, bad);
    interrupted(base);
    pinned_directory(dir);
    clean(dir);
    printf("DST seed=%" PRIu64 " passed\n", seed);
    return 0;
}
