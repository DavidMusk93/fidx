/* Synthetic values only. Build with libfidx; stdout is the independent oracle. */
#include "internal.h"
#include "workload.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t kSource[FIDX_SOURCE_BYTES] = {0x46, 0x49, 0x44, 0x58};
static const uint64_t kSeed = UINT64_C(0xfedcba9876543210);
static const uint32_t kRows[] = {2048, 12, 1024, 180000};
static const char *const kQueries[] = {"solo", "common", "absent", "a/range", "a", "", "abc/solo", "abc/common", "dense-8999"};

static void require(bool ok)
{
    if (!ok) {
        fputs("fixture generation failed\n", stderr);
        exit(1);
    }
}

static void path(char out[4096], const char *dir, const char *file)
{
    int n = snprintf(out, 4096, "%s/%s", dir, file);
    require(n > 0 && n < 4096);
}

static fidx_writer *build_layout(const char *file, unsigned version, const char *name, const char *pipe, uint16_t flags)
{
    fidx_writer *w;
    fidx_hash hash = version == 1 ? FIDX_HASH_FNV_MIX :
                     version == 2 ? FIDX_HASH_XXH64 : FIDX_HASH_XXH3_64;
    require(fidx_writer_open_hash(&w, file, kSource, name, pipe, hash, kSeed, 4, kRows) == FIDX_OK);
    if (version == 1) require(fidx_writer_set_bitmap_mode(w, FIDX_BITMAP_RAW) == FIDX_OK);
    if (version == 3) require(fidx_writer_use_v3(w) == FIDX_OK);
    if (version == 4) require(fidx_writer_use_v4(w) == FIDX_OK);
    if (version == 5) require(fidx_writer_use_v5(w) == FIDX_OK);
    if (version == 6) require(fidx_writer_use_v6(w) == FIDX_OK);
    if (version == 6 && flags != UINT16_MAX) require(fidx_writer_set_layout_flags(w, flags) == FIDX_OK);
    for (unsigned g = 0; g < 4; ++g) {
        if (kRows[g] < FIDX_MIN_ROWS) {
            require(fidx_writer_skip(w) == FIDX_OK);
            continue;
        }
        require(fidx_writer_begin(w) == FIDX_OK);
        for (uint32_t i = 0, next = 0; i < kRows[g]; ++i) {
            const char *key = NULL;
            char unique[48];
            if (g == 0) {
                key = i == 0 ? "" : i == 7 ? "solo" : i < 1200 && i % 3 != 0 ? "common" :
                      i == 1203 ? "a/range" : i == 2047 ? "abc/solo" : NULL;
            } else if (g == 2) {
                /* The same keys restart at local row zero after a skipped group. */
                key = i == 0 || i == 17 ? "" : i == 7 ? "solo" : NULL;
            } else if (g == 3 && version == 2 && i < 9000) {
                /* Dense no-run Roaring container inside a much larger slot domain. */
                do {
                    require(snprintf(unique, sizeof(unique), "roaring-%" PRIu32, next++) > 0);
                } while (fx_xxh64(unique, strlen(unique), kSeed) % fx_slots(kRows[g]) >= 65536);
                key = unique;
            } else if (g == 3 && version == 6 && flags != UINT16_MAX && i < 9000) {
                require(snprintf(unique, sizeof(unique), "dense-%" PRIu32, i) > 0);
                key = unique;
            }
            require(fidx_writer_add(w, key, key ? strlen(key) : 0) == FIDX_OK);
        }
        require(fidx_writer_end(w) == FIDX_OK);
    }
    return w;
}

static fidx_writer *build(const char *file, unsigned version, const char *name, const char *pipe)
{
    return build_layout(file, version, name, pipe, UINT16_MAX);
}

static void oracle(const char *file, const char *name, const char *column)
{
    fidx_reader *r;
    require(fidx_reader_open(&r, file, kSource, column) == FIDX_OK);
    for (unsigned g = 0; g < 4; ++g) {
        for (unsigned q = 0; q < sizeof(kQueries) / sizeof(*kQueries); ++q) {
            for (unsigned pred = 1; pred <= 2; ++pred) {
                const char *key = kQueries[q];
                fidx_rows out;
                fidx_status status = fidx_lookup(r, g, kRows[g], (fidx_predicate)pred, key, strlen(key), &out);
                require(status == FIDX_OK || status == FIDX_UNAVAILABLE);
                printf("q\t%s\t%s\t%u\t%u\t%s\t%d\t%" PRIu32 "\t", name, column, g, pred, key, status, out.count);
                if (status == FIDX_OK)
                    for (uint32_t i = 0; i < out.count; ++i) printf("%s%" PRIu32, i ? "," : "", out.rows[i]);
                puts("");
                fidx_rows_free(&out);
            }
        }
    }
    fidx_reader_close(r);
}

static void write_map(const char *file, fidx_writer *w)
{
    enum { MAP_DIRECTORY = 16 + 4 * 32, PAGE_COUNT = 7 };
    uint8_t map[MAP_DIRECTORY + PAGE_COUNT * 24] = {0};
    memcpy(map, "PMAP", 4);
    fx_put32(map + 4, 1);
    fx_put32(map + 8, 4);
    fx_put32(map + 12, 1);
    const uint32_t pages[] = {4, 1, 1, 1};
    unsigned page = 0;
    uint64_t parquet_at = 4096;
    for (unsigned g = 0; g < 4; ++g) {
        uint8_t *entry = map + 16 + g * 32;
        if (!g) {
            fx_put64(entry, parquet_at);
            fx_put32(entry + 8, 64);
            parquet_at += 64;
        }
        fx_put32(entry + 12, pages[g]);
        fx_put64(entry + 16, MAP_DIRECTORY + page * 24);
        for (unsigned p = 0; p < pages[g]; ++p, ++page) {
            uint8_t *record = map + MAP_DIRECTORY + page * 24;
            uint32_t rows = kRows[g] / pages[g], bytes = 128 + page * 16;
            fx_put64(record, parquet_at);
            fx_put32(record + 8, bytes);
            fx_put32(record + 12, p * rows);
            fx_put32(record + 16, rows);
            fx_put32(record + 20, !g && p < 2);
            parquet_at += bytes;
        }
    }
    require(fidx_block_commit_with_page_map(file, &w, 1, map, sizeof(map)) == FIDX_OK);
    require(fidx_verify_file(file) == FIDX_OK);
}

static void hash_oracle(void)
{
    uint8_t bytes[4097];
    for (unsigned i = 0; i < sizeof(bytes); ++i) bytes[i] = (uint8_t)(i * 97u + i / 7u + 128u);
    for (size_t len = 0; len <= sizeof(bytes); ++len) {
        if (len > 256 && len % 127 && len != 1024 && len != 1025 && len != 2048 && len != 4097) continue;
        for (unsigned s = 0; s < 3; ++s) {
            uint64_t seed = s == 0 ? 0 : s == 1 ? kSeed : UINT64_MAX;
            printf("h\t%zu\t%" PRIx64 "\t%" PRIx64 "\t%" PRIx64 "\t%" PRIx64 "\t%08" PRIx32 "\t%08" PRIx32 "\n",
                   len, seed, fx_fnv(bytes, len, seed), fx_xxh64(bytes, len, seed), fx_xxh3(bytes, len, seed),
                   fx_crc(bytes, len), fx_crc32c(0, bytes, len));
        }
    }
}

/* FIDB v1 has no current writer. Wrap a real C member using the old
 * contiguous envelope (no alignment padding). */
static void block_one(const char *dir)
{
    char member[4096], block[4096];
    path(member, dir, "v1.fidx");
    path(block, dir, "block1.fidx");
    FILE *in = fopen(member, "rb"), *out = fopen(block, "wb");
    require(in && out && !fseek(in, 0, SEEK_END));
    long size = ftell(in);
    require(size > 0 && !fseek(in, 0, SEEK_SET));
    uint8_t header[75] = {0};
    memcpy(header, "FIDB", 4);
    fx_put32(header + 4, 1);
    fx_put32(header + 8, sizeof(header));
    fx_put32(header + 12, 1);
    memcpy(header + 16, kSource, sizeof(kSource));
    fx_put64(header + 48, sizeof(header));
    fx_put64(header + 56, (uint64_t)size);
    fx_put32(header + 64, 3);
    memcpy(header + 68, "key", 3);
    fx_put32(header + 71, fx_crc(header, 71));
    require(fwrite(header, 1, sizeof(header), out) == sizeof(header));
    uint8_t bytes[4096];
    for (size_t n; (n = fread(bytes, 1, sizeof(bytes), in));)
        require(fwrite(bytes, 1, n, out) == n);
    require(!ferror(in) && !fclose(in) && !fclose(out));
    oracle(block, "block1.fidx", "key");
}

/* The shared layout is unchanged; preserve a sealed FIDB v5 read oracle. */
static void legacy_shared(const char *dir, const char *input, const char *name)
{
    char original[4096], output[4096];
    path(original, dir, input);
    path(output, dir, name);
    FILE *in = fopen(original, "rb");
    require(in && !fseek(in, 0, SEEK_END));
    long size = ftell(in);
    require(size >= FX_SHARED_PREFIX + FX_CRC && !fseek(in, 0, SEEK_SET));
    uint8_t *bytes = malloc((size_t)size);
    require(bytes && fread(bytes, 1, (size_t)size, in) == (size_t)size && !fclose(in));
    require(!memcmp(bytes, "FIDX", 4) && fx_u32(bytes + 4) == FX_BLOCK_FIDX);
    memcpy(bytes, "FIDB", 4);
    fx_put32(bytes + 4, FX_BLOCK_SHARED);
    fx_put32(bytes + size - FX_CRC, fx_crc32c(0, bytes, (size_t)size - FX_CRC));
    FILE *out = fopen(output, "wb");
    require(out && fwrite(bytes, 1, (size_t)size, out) == (size_t)size && !fclose(out));
    free(bytes);
    require(fidx_verify_file(output) == FIDX_OK);
    oracle(output, name, "key");
}

static void corpus_oracle(const char *sidecar, const char *workload)
{
    bw_workload work;
    require(bw_load(workload, &work) != 0);
    FILE *file = fopen(sidecar, "rb");
    uint8_t prefix[72];
    require(file && fread(prefix, 1, sizeof(prefix), file) == sizeof(prefix) && !fclose(file));
    bool block = !memcmp(prefix, "FIDB", 4) ||
                 (!memcmp(prefix, "FIDX", 4) && fx_u32(prefix + 4) == FX_BLOCK_FIDX);
    const uint8_t *source = prefix + (block ? 16 : 36);
    fidx_reader *readers[BW_COLS];
    for (unsigned c = 0; c < BW_COLS; ++c)
        require(fidx_reader_open(&readers[c], sidecar, source, bw_names[c]) == FIDX_OK);
    for (uint32_t q = 0; q < work.query_count; ++q) {
        for (uint32_t t = 0; t < work.queries[q].count; ++t) {
            const bw_term *term = &work.queries[q].terms[t];
            for (uint32_t g = 0; g < work.groups; ++g) {
                fidx_rows out;
                fidx_status status = fidx_lookup(readers[term->column], g, work.rows[g],
                    (fidx_predicate)term->predicate, term->key, term->size, &out);
                require(status == FIDX_OK || status == FIDX_UNAVAILABLE);
                printf("r\t%" PRIu32 "\t%" PRIu32 "\t%" PRIu32 "\t%d\t%" PRIu32 "\t",
                    q, t, g, status, out.count);
                if (status == FIDX_OK)
                    for (uint32_t i = 0; i < out.count; ++i) printf("%s%" PRIu32, i ? "," : "", out.rows[i]);
                puts("");
                fidx_rows_free(&out);
            }
        }
    }
    for (unsigned c = 0; c < BW_COLS; ++c) fidx_reader_close(readers[c]);
    bw_free(&work);
}

int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "--corpus")) {
        corpus_oracle(argv[2], argv[3]);
        return 0;
    }
    require(argc == 2);
    char output[4096];
    for (unsigned version = 1; version <= 6; ++version) {
        char name[] = "v1.fidx";
        name[1] = (char)('0' + version);
        path(output, argv[1], name);
        fidx_writer *w = build(output, version, "key", "h(r)");
        if (version >= 3) {
            char package[] = "block2.fidx";
            package[5] = version == 6 ? '7' : version == 5 ? '3' : '2';
            char block[4096];
            path(block, argv[1], package);
            if (version != 4) {
                require(fidx_block_commit(block, &w, 1) == FIDX_OK);
                oracle(block, package, "key");
            }
            if (version == 6) {
                path(block, argv[1], "demo.fidx");
                write_map(block, w);
                oracle(block, "demo.fidx", "key");
            }
        }
        require(fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
        oracle(output, name, "key");
    }
    char first[4096], second[4096];
    path(first, argv[1], "shared-key.fidx");
    path(second, argv[1], "shared-prefix.fidx");
    fidx_writer *shared[] = {build(second, 6, "prefix", "h(sub(r, 0, 2))"),
                             build(first, 6, "key", "h(r)")};
    path(output, argv[1], "shared.fidx");
    require(fidx_block_commit(output, shared, 2) == FIDX_OK);
    require(fidx_verify_file(output) == FIDX_OK);
    oracle(output, "shared.fidx", "key");
    legacy_shared(argv[1], "shared.fidx", "shared-legacy.fidx");
    legacy_shared(argv[1], "demo.fidx", "block5.fidx");
    fidx_writer_close(shared[0]);
    fidx_writer_close(shared[1]);
    for (uint16_t flags = 0; flags <= 3; ++flags) {
        char name[] = "v6-flags0.fidx";
        name[8] = (char)('0' + flags);
        path(output, argv[1], name);
        fidx_writer *w = build_layout(output, 6, "key", "h(r)", flags);
        require(fidx_writer_commit(w) == FIDX_OK);
        fidx_writer_close(w);
        oracle(output, name, "key");
    }
    path(output, argv[1], "prefix.fidx");
    fidx_writer *prefix = build(output, 5, "prefix", "h(sub(r, 0, 2))");
    require(fidx_writer_commit(prefix) == FIDX_OK);
    fidx_writer_close(prefix);
    oracle(output, "prefix.fidx", "prefix");
    path(output, argv[1], "suffix.fidx");
    fidx_writer *suffix = build(output, 5, "suffix", " h ( sub ( r, - 4 , 3 ) ) ");
    require(fidx_writer_commit(suffix) == FIDX_OK);
    fidx_writer_close(suffix);
    oracle(output, "suffix.fidx", "suffix");
    block_one(argv[1]);
    hash_oracle();
    return 0;
}
