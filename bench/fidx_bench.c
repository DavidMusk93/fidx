#include "workload.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

static bool tracking;
static size_t allocs, preads;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
ssize_t __real_pread(int fd, void *ptr, size_t size, off_t at);
ssize_t __real_pread64(int fd, void *ptr, size_t size, off_t at);

void *__wrap_malloc(size_t size)
{
    allocs += tracking;
    return __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size)
{
    allocs += tracking;
    return __real_calloc(count, size);
}

void *__wrap_realloc(void *ptr, size_t size)
{
    allocs += tracking;
    return __real_realloc(ptr, size);
}

ssize_t __wrap_pread(int fd, void *ptr, size_t size, off_t at)
{
    preads += tracking;
    return __real_pread(fd, ptr, size, at);
}

ssize_t __wrap_pread64(int fd, void *ptr, size_t size, off_t at)
{
    preads += tracking;
    return __real_pread64(fd, ptr, size, at);
}

static uint64_t now(clockid_t clock)
{
    struct timespec t;
    if (clock_gettime(clock, &t)) abort();
    return (uint64_t)t.tv_sec * UINT64_C(1000000000) + (uint64_t)t.tv_nsec;
}

static uint64_t storage_bytes(void)
{
    FILE *file = fopen("/proc/self/io", "r");
    if (!file) return UINT64_MAX;
    char line[128];
    uint64_t bytes = UINT64_MAX;
    while (fgets(line, sizeof(line), file))
        if (sscanf(line, "read_bytes: %" SCNu64, &bytes) == 1) break;
    fclose(file);
    return bytes;
}

static bool check(fidx_status status)
{
    if (status == FIDX_OK) return true;
    fprintf(stderr, "fidx: %s\n", fidx_status_string(status));
    return false;
}

static uint64_t logical_bytes(fidx_reader *const readers[BW_COLS])
{
    uint64_t size = 0;
    for (unsigned c = 0; c < BW_COLS; ++c) size += fidx_reader_io_stats(readers[c]).bytes_read;
    return size;
}

static bool query_one(const bw_workload *work, uint32_t q, fidx_reader *const readers[BW_COLS],
                       fidx_scratch *scratch, const char *cache)
{
    const bw_query *query = &work->queries[q];
    fidx_term terms[BW_COLS];
    for (uint32_t t = 0; t < query->count; ++t) {
        const bw_term *term = &query->terms[t];
        terms[t] = (fidx_term){readers[term->column], (fidx_predicate)term->predicate,
                              term->key, term->size};
    }
    uint64_t bytes = logical_bytes(readers), disk = cache ? storage_bytes() : 0;
    uint64_t candidates = 0, fallback = 0;
    allocs = preads = 0;
    uint64_t before = now(CLOCK_MONOTONIC);
    tracking = true;
    bool ok = true;
    for (uint32_t g = 0; g < work->groups; ++g) {
        fidx_rows out;
        fidx_status status = query->count == 1 ?
            fidx_lookup_into(terms[0].index, g, work->rows[g], terms[0].predicate,
                             terms[0].key, terms[0].key_size, scratch, &out) :
            fidx_and_into(g, work->rows[g], terms, query->count, scratch, &out);
        if (status == FIDX_UNAVAILABLE) ++fallback;
        else if (status == FIDX_OK) candidates += out.count;
        else {
            tracking = false;
            ok = check(status);
            break;
        }
    }
    tracking = false;
    uint64_t elapsed = now(CLOCK_MONOTONIC) - before;
    if (ok && cache) {
        uint64_t after = storage_bytes();
        printf("{\"cache\":\"%s\",\"query\":%" PRIu32 ",\"terms\":%" PRIu32
               ",\"hits\":%" PRIu32 ",\"ns\":%" PRIu64 ",\"allocs\":%zu,\"preads\":%zu"
               ",\"logical_bytes\":%" PRIu64 ",\"kernel_bytes\":",
               cache, q, query->count, query->hits, elapsed, allocs, preads,
               logical_bytes(readers) - bytes);
        if (disk == UINT64_MAX || after == UINT64_MAX || after < disk) fputs("null", stdout);
        else printf("%" PRIu64, after - disk);
        printf(",\"candidates\":%" PRIu64 ",\"fallback_groups\":%" PRIu64 "}\n",
               candidates, fallback);
    }
    return ok;
}

static bool open_readers(const bw_workload *work, char *const paths[BW_COLS],
                          fidx_reader *readers[BW_COLS])
{
    for (unsigned c = 0; c < BW_COLS; ++c)
        if (!check(fidx_reader_open(&readers[c], paths[c], work->source, bw_names[c]))) return false;
    return true;
}

static void close_readers(fidx_reader *readers[BW_COLS])
{
    for (unsigned c = 0; c < BW_COLS; ++c) {
        fidx_reader_close(readers[c]);
        readers[c] = NULL;
    }
}

static bool lookup(const bw_workload *work, const char *dir, unsigned repeats)
{
    fidx_reader *readers[BW_COLS] = {0};
    char *paths[BW_COLS] = {0};
    fidx_scratch *scratch = NULL;
    uint32_t capacity = 0;
    for (uint32_t g = 0; g < work->groups; ++g)
        if (work->rows[g] > capacity) capacity = work->rows[g];
    bool ok = work->query_count && check(fidx_scratch_open(&scratch)) &&
              check(fidx_scratch_reserve(scratch, capacity, BW_COLS));
    for (unsigned c = 0; ok && c < BW_COLS; ++c) {
        paths[c] = bw_path(dir, bw_names[c], ".fidx");
        ok = paths[c] != NULL;
    }
    for (unsigned rep = 0; ok && rep < repeats; ++rep)
        for (uint32_t q = 0; ok && q < work->query_count; ++q) {
            for (unsigned c = 0; ok && c < BW_COLS; ++c) ok = bw_evict(paths[c]);
            ok = ok && open_readers(work, paths, readers) &&
                 query_one(work, q, readers, scratch, "cold");
            close_readers(readers);
        }
    ok = ok && open_readers(work, paths, readers);
    for (uint32_t q = 0; ok && q < work->query_count; ++q)
        ok = query_one(work, q, readers, scratch, NULL);
    for (unsigned rep = 0; ok && rep < repeats; ++rep)
        for (uint32_t q = 0; ok && q < work->query_count; ++q)
            ok = query_one(work, q, readers, scratch, "warm");
    close_readers(readers);
    for (unsigned c = 0; c < BW_COLS; ++c) free(paths[c]);
    fidx_scratch_close(scratch);
    return ok;
}

/* Measure the actual merge, without averaging it with groups where a filter
 * alone settled the conjunction. Counts used to select pairs are untimed. */
static bool merge_pairs(const bw_workload *work, const char *dir, unsigned repeats)
{
    fidx_reader *readers[BW_COLS] = {0};
    char *paths[BW_COLS] = {0};
    fidx_scratch *scratch = NULL;
    uint32_t capacity = 0;
    for (uint32_t g = 0; g < work->groups; ++g)
        if (work->rows[g] > capacity) capacity = work->rows[g];
    bool ok = work->query_count && check(fidx_scratch_open(&scratch)) &&
              check(fidx_scratch_reserve(scratch, capacity, 2));
    for (unsigned c = 0; ok && c < BW_COLS; ++c) {
        paths[c] = bw_path(dir, bw_names[c], ".fidx");
        ok = paths[c] != NULL;
    }
    ok = ok && open_readers(work, paths, readers);
    uint32_t cases = 0;
    for (uint32_t q = 0; ok && q < work->query_count; ++q) {
        const bw_query *query = &work->queries[q];
        if (query->count < 2) continue;
        for (uint32_t g = 0; ok && g < work->groups; ++g) {
            fidx_term terms[BW_COLS];
            uint32_t counts[BW_COLS] = {0};
            for (uint32_t t = 0; ok && t < query->count; ++t) {
                const bw_term *key = &query->terms[t];
                terms[t] = (fidx_term){readers[key->column], (fidx_predicate)key->predicate,
                                      key->key, key->size};
                fidx_rows got;
                fidx_status status = fidx_lookup_into(terms[t].index, g, work->rows[g],
                    terms[t].predicate, terms[t].key, terms[t].key_size, scratch, &got);
                if (status == FIDX_OK) counts[t] = got.count;
                else if (status != FIDX_UNAVAILABLE) ok = check(status);
            }
            for (uint32_t i = 0; ok && i < query->count; ++i) {
                for (uint32_t j = i + 1; ok && j < query->count; ++j) {
                    uint32_t small = counts[i] < counts[j] ? counts[i] : counts[j];
                    uint32_t large = counts[i] > counts[j] ? counts[i] : counts[j];
                    if (small < 2 || (small < 8 && large < 16 * small)) continue;
                    fidx_term pair[] = {terms[i], terms[j]};
                    fidx_rows got;
                    fidx_status expected = fidx_and_into(g, work->rows[g], pair, 2, scratch, &got);
                    if (expected != FIDX_OK && expected != FIDX_UNAVAILABLE) {
                        ok = check(expected);
                        break;
                    }
                    uint32_t count = got.count;
                    uint64_t checksum = 0;
                    for (uint32_t k = 0; k < count; ++k)
                        checksum = checksum * 31 + got.rows[k];
                    uint64_t start = now(CLOCK_MONOTONIC);
                    for (unsigned rep = 0; ok && rep < repeats; ++rep)
                        ok = fidx_and_into(g, work->rows[g], pair, 2, scratch, &got) == expected &&
                             got.count == count;
                    uint64_t elapsed = now(CLOCK_MONOTONIC) - start;
                    ++cases;
                    printf("{\"case\":%" PRIu32 ",\"small\":%" PRIu32 ",\"large\":%" PRIu32
                           ",\"ns\":%.3f,\"status\":%d,\"count\":%" PRIu32
                           ",\"checksum\":\"%016" PRIx64 "\"}\n",
                           cases, small, large, (double)elapsed / repeats, (int)expected, count,
                           checksum);
                }
            }
        }
    }
    close_readers(readers);
    for (unsigned c = 0; c < BW_COLS; ++c) free(paths[c]);
    fidx_scratch_close(scratch);
    return ok;
}

static bool build_column(const bw_workload *work, const char *input, const char *out,
                          unsigned column, unsigned version, uint64_t *metrics)
{
    FILE *file = fopen(input, "rb");
    fidx_writer *writer = NULL;
    char magic[4];
    uint64_t wall = now(CLOCK_MONOTONIC), cpu = now(CLOCK_PROCESS_CPUTIME_ID);
    bool ok = file && bw_read(file, magic, sizeof(magic)) && !memcmp(magic, "FBB1", 4) &&
              check(fidx_writer_open_hash(&writer, out, work->source, bw_names[column],
                                          bw_pipes[column], FIDX_HASH_XXH64, 1729,
                                          work->groups, work->rows));
    if (ok && version == 4) ok = check(fidx_writer_use_v4(writer));
    if (ok && version == 5) ok = check(fidx_writer_use_v5(writer));
    if (ok && version == 3) ok = check(fidx_writer_use_v3(writer));
    metrics[1] += now(CLOCK_MONOTONIC) - wall;
    metrics[2] += now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
    uint8_t *buffer = NULL;
    size_t capacity = 0;
    for (uint32_t g = 0; ok && g < work->groups; ++g) {
        uint32_t rows = work->rows[g], seen = 0;
        wall = now(CLOCK_MONOTONIC);
        cpu = now(CLOCK_PROCESS_CPUTIME_ID);
        ok = check(rows < FIDX_MIN_ROWS ? fidx_writer_skip(writer) : fidx_writer_begin(writer));
        metrics[1] += now(CLOCK_MONOTONIC) - wall;
        metrics[2] += now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
        if (rows < FIDX_MIN_ROWS) continue;
        while (ok && seen < rows) {
            uint32_t n, width, values, valid;
            ok = bw_u32(file, &n) && n && n <= rows - seen &&
                 bw_u32(file, &width) && (width == 4 || width == 8) &&
                 bw_u32(file, &values) && bw_u32(file, &valid) &&
                 (!valid || valid == (n + 7) / 8);
            if (!ok) break;
            size_t offsets = ((size_t)n + 1) * width;
            uint64_t total = (uint64_t)offsets + values + valid;
            if (total > SIZE_MAX) {
                ok = false;
                break;
            }
            if (total > capacity) {
                void *grown = realloc(buffer, (size_t)total);
                if (!grown) {
                    ok = false;
                    break;
                }
                buffer = grown;
                capacity = (size_t)total;
            }
            ok = bw_read(file, buffer, (size_t)total);
            if (!ok) break;
            wall = now(CLOCK_MONOTONIC);
            cpu = now(CLOCK_PROCESS_CPUTIME_ID);
            ok = check(fidx_writer_batch(writer, n, buffer, offsets, width, buffer + offsets,
                                         values, valid ? buffer + offsets + values : NULL, valid, 0));
            metrics[0] += total;
            metrics[1] += now(CLOCK_MONOTONIC) - wall;
            metrics[2] += now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
            seen += n;
        }
        if (ok) {
            wall = now(CLOCK_MONOTONIC);
            cpu = now(CLOCK_PROCESS_CPUTIME_ID);
            ok = check(fidx_writer_end(writer));
            metrics[1] += now(CLOCK_MONOTONIC) - wall;
            metrics[2] += now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
        }
    }
    if (ok && fgetc(file) == EOF && !ferror(file)) {
        wall = now(CLOCK_MONOTONIC);
        cpu = now(CLOCK_PROCESS_CPUTIME_ID);
        ok = check(fidx_writer_commit(writer));
        metrics[1] += now(CLOCK_MONOTONIC) - wall;
        metrics[2] += now(CLOCK_PROCESS_CPUTIME_ID) - cpu;
        struct stat st;
        if (ok && !stat(out, &st)) metrics[3] += (uint64_t)st.st_size;
        else ok = false;
    } else ok = false;
    free(buffer);
    fidx_writer_close(writer);
    if (file && fclose(file)) ok = false;
    return ok;
}

static bool build(const bw_workload *work, const char *buffers, const char *output, unsigned version)
{
    uint64_t m[4] = {0};
    const uint32_t endian = 1;
    if (!*(const uint8_t *)&endian) {
        fputs("benchmark buffers require a little-endian host\n", stderr);
        return false;
    }
    for (unsigned c = 0; c < BW_COLS; ++c) {
        char *input = bw_path(buffers, bw_names[c], ".buffers");
        char *out = bw_path(output, bw_names[c], ".fidx");
        bool ok = input && out && build_column(work, input, out, c, version, m);
        free(input);
        free(out);
        if (!ok) return false;
    }
    printf("{\"version\":%u,\"input_bytes\":%" PRIu64 ",\"wall_ns\":%" PRIu64
           ",\"cpu_ns\":%" PRIu64 ",\"sidecar_bytes\":%" PRIu64 ",\"gb_s\":%.6f}\n",
           version, m[0], m[1], m[2], m[3], m[1] ? (double)m[0] / (double)m[1] : 0.0);
    return true;
}

int main(int argc, char **argv)
{
    bool look = (argc == 4 || argc == 5) && !strcmp(argv[1], "lookup");
    bool merge = (argc == 4 || argc == 5) && !strcmp(argv[1], "merge");
    bool make = argc == 6 && !strcmp(argv[1], "build");
    if (!look && !merge && !make) {
        fputs("usage: fidx-bench lookup WORKLOAD INDEX_DIR [REPEATS]\n"
              "       fidx-bench merge WORKLOAD INDEX_DIR [REPEATS]\n"
              "       fidx-bench build WORKLOAD BUFFER_DIR INDEX_DIR VERSION\n", stderr);
        return 2;
    }
    char *end;
    const char *arg = make ? argv[5] : argc == 5 ? argv[4] : merge ? "32" : "1";
    unsigned long value = strtoul(arg, &end, 10);
    if (!*arg || *end || !value || (make ? value < 2 || value > 5 : value > 100)) return 2;
    bw_workload work;
    if (!bw_load(argv[2], &work)) {
        fputs("could not read benchmark workload\n", stderr);
        return 1;
    }
    umask(077);
    bool ok = look ? lookup(&work, argv[3], (unsigned)value) :
              merge ? merge_pairs(&work, argv[3], (unsigned)value) :
                     build(&work, argv[3], argv[4], (unsigned)value);
    bw_free(&work);
    if (!ok) fputs("benchmark failed\n", stderr);
    return ok ? 0 : 1;
}
