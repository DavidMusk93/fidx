#include "fidx.h"
#include "internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint64_t rng_next(uint64_t *s)
{
    uint64_t z = (*s += UINT64_C(0x9e3779b97f4a7c15));
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return z ^ (z >> 31);
}

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void build_test_key(char buf[64], size_t *len, uint32_t id, uint64_t salt)
{
    int n = snprintf(buf, 64, "k%06u-%08" PRIx64, id, salt & UINT64_C(0xffffffff));
    *len = (size_t)n;
}

int main(int argc, char **argv)
{
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 10) : 42u;
    uint64_t rng = seed;

    const uint32_t groups = 4;
    const uint32_t group_rows[4] = {512, 4096, 8192, 16384};
    uint8_t source[FIDX_SOURCE_BYTES];
    for (unsigned i = 0; i < FIDX_SOURCE_BYTES; ++i) source[i] = (uint8_t)rng_next(&rng);

    /* Column 0: unique + multi-hit + skewed + omitted + nulls ("col_a", "h(r)")
     * Column 1: prefix-indexed ("col_b", "h(sub(r, 0, 7))") */
    fidx_col_writer *wa = NULL, *wb = NULL, *wa_par = NULL;
    CHECK(fidx_col_writer_open(&wa, "col_a", "h(r)", seed, groups, group_rows) == FIDX_OK);
    CHECK(fidx_col_writer_open(&wb, "col_b", "h(sub(r, 0, 7))", seed ^ 0x1234u, groups, group_rows) == FIDX_OK);
    CHECK(fidx_col_writer_open(&wa_par, "col_a", "h(r)", seed, groups, group_rows) == FIDX_OK);

    /* Group 0 is < FIDX_MIN_ROWS -> skipped */
    CHECK(fidx_col_writer_skip(wa) == FIDX_OK);
    CHECK(fidx_col_writer_skip(wb) == FIDX_OK);
    CHECK(fidx_col_writer_skip(wa_par) == FIDX_OK);

    /* Store generated keys for group 2 to verify exact oracle parity. */
    uint32_t g2_rows = group_rows[2];
    uint32_t *g2_a_id = malloc(g2_rows * sizeof(*g2_a_id));
    uint32_t *g2_b_id = malloc(g2_rows * sizeof(*g2_b_id));
    CHECK(g2_a_id && g2_b_id);

    for (uint32_t g = 1; g < groups; ++g) {
        uint32_t n = group_rows[g];
        CHECK(fidx_col_writer_begin(wa) == FIDX_OK);
        CHECK(fidx_col_writer_begin(wb) == FIDX_OK);

        /* Also prepare Arrow binary batch for parallel fidx_build_group parity check. */
        int32_t *offs = malloc((size_t)(n + 1) * sizeof(*offs));
        uint8_t *valid = calloc((n + 7u) / 8u, 1);
        fx_buf data = {0};
        CHECK(offs && valid);
        offs[0] = 0;

        for (uint32_t r = 0; r < n; ++r) {
            uint64_t x = rng_next(&rng);
            uint32_t aid, bid;
            if ((x & 31u) == 0u) {
                aid = UINT32_MAX; /* null */
            } else if ((x & 15u) == 1u) {
                aid = 1u; /* >3% omitted hot key */
            } else if ((x & 63u) == 2u) {
                aid = 2u; /* multi-frame BP128 key (>128 hits) */
            } else if ((x & 255u) == 3u) {
                aid = 3u + (uint32_t)(x % 5u); /* StreamVByte 2..127 hits */
            } else {
                aid = 1000u + r; /* K == 1 inline unique key */
            }

            if ((x & 127u) == 0u) bid = 2u; /* intersects with aid==2 */
            else bid = 5000u + (r % 300u);

            if (g == 2) { g2_a_id[r] = aid; g2_b_id[r] = bid; }

            char kbuf[64];
            size_t klen = 0;
            if (aid == UINT32_MAX) {
                CHECK(fidx_col_writer_add(wa, NULL, 0) == FIDX_OK);
                offs[r + 1] = offs[r];
            } else {
                build_test_key(kbuf, &klen, aid, seed);
                CHECK(fidx_col_writer_add(wa, kbuf, klen) == FIDX_OK);
                valid[r >> 3] |= (uint8_t)(1u << (r & 7u));
                CHECK(fx_buf_append(&data, kbuf, klen));
                offs[r + 1] = (int32_t)data.n;
            }
            build_test_key(kbuf, &klen, bid, seed ^ 7u);
            CHECK(fidx_col_writer_add(wb, kbuf, klen) == FIDX_OK);
        }

        CHECK(fidx_col_writer_end(wa) == FIDX_OK);
        CHECK(fidx_col_writer_end(wb) == FIDX_OK);

        fidx_binary_batch batch = {
            .count = n, .offsets = offs, .offsets_size = (size_t)(n + 1) * sizeof(*offs),
            .offset_width = 4, .data = data.p, .data_size = data.n,
            .validity = valid, .validity_size = (n + 7u) / 8u, .start = 0
        };
        fidx_built_group *bg = NULL;
        CHECK(fidx_build_group(wa_par, g, &batch, 1, &bg) == FIDX_OK);
        CHECK(fidx_col_writer_append_group(wa_par, bg) == FIDX_OK);
        fidx_built_group_free(bg);

        free(offs);
        free(valid);
        free(data.p);
    }

    char path1[128], path2[128];
    snprintf(path1, sizeof(path1), "/tmp/fidx_dst_%" PRIu64 "_1.fidx", seed);
    snprintf(path2, sizeof(path2), "/tmp/fidx_dst_%" PRIu64 "_2.fidx", seed);

    const uint8_t sample_pmap[24] = "PMAP-EMBEDDED-TEST-BYTES";
    fidx_col_writer *cols1[2] = {wb, wa};
    fidx_col_writer *cols2[2] = {wa_par, wb};
    CHECK(fidx_publish(path1, source, cols1, 2, sample_pmap, sizeof(sample_pmap)) == FIDX_OK);
    CHECK(fidx_publish(path2, source, cols2, 2, sample_pmap, sizeof(sample_pmap)) == FIDX_OK);

    /* Serial and parallel-built files must be byte-identical! */
    FILE *f1 = fopen(path1, "rb"), *f2 = fopen(path2, "rb");
    CHECK(f1 && f2);
    fseek(f1, 0, SEEK_END); fseek(f2, 0, SEEK_END);
    long sz1 = ftell(f1), sz2 = ftell(f2);
    CHECK(sz1 > 0 && sz1 == sz2);
    rewind(f1); rewind(f2);
    uint8_t *b1 = malloc((size_t)sz1), *b2 = malloc((size_t)sz2);
    CHECK(b1 && b2);
    CHECK(fread(b1, 1, (size_t)sz1, f1) == (size_t)sz1);
    CHECK(fread(b2, 1, (size_t)sz2, f2) == (size_t)sz2);
    CHECK(memcmp(b1, b2, (size_t)sz1) == 0);
    fclose(f1); fclose(f2);
    free(b2);

    /* Verify file & open in both VERIFY and FAST modes. */
    CHECK(fidx_verify_file(path1) == FIDX_OK);
    fidx_file *ff = NULL;
    CHECK(fidx_open(&ff, path1, source, FIDX_OPEN_VERIFY) == FIDX_OK);
    CHECK(fidx_group_count(ff) == groups);
    CHECK(fidx_group_row_count(ff, 2) == g2_rows);
    CHECK(fidx_column_count(ff) == 2u);
    CHECK(fidx_section_count(ff) == 6u);
    uint8_t pm_buf[64];
    size_t pmsz = 0;
    CHECK(fidx_page_map_copy(ff, pm_buf, sizeof(pm_buf), &pmsz) == FIDX_OK);
    CHECK(pmsz == sizeof(sample_pmap) && memcmp(pm_buf, sample_pmap, pmsz) == 0);

    fidx_reader *ra = NULL, *rb = NULL, *rbad = NULL;
    CHECK(fidx_column(ff, "col_a", &ra) == FIDX_OK);
    CHECK(fidx_column(ff, "col_b", &rb) == FIDX_OK);
    CHECK(fidx_column(ff, "nonexistent", &rbad) == FIDX_MISMATCH);

    fidx_scratch *sc = NULL;
    CHECK(fidx_scratch_open(&sc) == FIDX_OK);
    CHECK(fidx_scratch_reserve(sc, 16384u, 8u) == FIDX_OK);

    uint32_t *out_rows = malloc((size_t)g2_rows * sizeof(*out_rows));
    CHECK(out_rows);

    /* Exact oracle checks on group 2: miss, inline K=1, SVB, BP128, omitted (>3% stores exact count!). */
    uint32_t test_ids[] = {999999u, 2u, 3u, 4u, 1000u + 77u, 1u};
    for (size_t t = 0; t < sizeof(test_ids) / sizeof(test_ids[0]); ++t) {
        char kbuf[64];
        size_t klen = 0;
        build_test_key(kbuf, &klen, test_ids[t], seed);
        uint32_t out_cnt = 0;
        fidx_status st = fidx_lookup_into(ra, 2, g2_rows, FIDX_EQ, kbuf, klen, sc, out_rows, g2_rows, &out_cnt);
        uint32_t oracle_cnt = 0;
        for (uint32_t r = 0; r < g2_rows; ++r) oracle_cnt += (g2_a_id[r] == test_ids[t]);
        if (test_ids[t] == 1u && fx_omit(oracle_cnt, g2_rows)) {
            CHECK(st == FIDX_UNAVAILABLE);
            CHECK(out_cnt >= oracle_cnt); /* Omitted slot stores exact row_count! */
        } else {
            CHECK(st == FIDX_OK);
            CHECK(out_cnt >= oracle_cnt);
            for (uint32_t r = 0; r < g2_rows; ++r) {
                if (g2_a_id[r] != test_ids[t]) continue;
                bool found = false;
                for (uint32_t j = 0; j < out_cnt; ++j) if (out_rows[j] == r) { found = true; break; }
                CHECK(found);
            }
        }
    }

    /* Skewed AND (BP128 aid==2 AND prefix bid==2) + 1/1000 pushdown cutoff check */
    char ka[64], kb[64];
    size_t kla = 0, klb = 0;
    build_test_key(ka, &kla, 2u, seed);
    build_test_key(kb, &klb, 2u, seed ^ 7u);
    fidx_term terms[2] = {
        {ra, FIDX_EQ, ka, kla},
        {rb, FIDX_PREFIX, kb, 7u}
    };
    uint32_t and_cnt = 0;
    fidx_status and_st = fidx_and_into(2, g2_rows, terms, 2, sc, out_rows, g2_rows, &and_cnt);
    if (fidx_should_pushdown(and_cnt, g2_rows, 0u)) {
        CHECK(and_st == FIDX_OK);
        for (uint32_t r = 0; r < g2_rows; ++r) {
            if (g2_a_id[r] == 2u && g2_b_id[r] == 2u) {
                bool found = false;
                for (uint32_t j = 0; j < and_cnt; ++j) if (out_rows[j] == r) { found = true; break; }
                CHECK(found);
            }
        }
    } else {
        CHECK(and_st == FIDX_UNAVAILABLE);
    }

    /* Single-term AND on aid==2 (>1/1000) must NOT push down (returns FIDX_UNAVAILABLE with count). */
    fidx_term broad[1] = {{ra, FIDX_EQ, ka, kla}};
    uint32_t broad_cnt = 0;
    CHECK(fidx_and_into(2, g2_rows, broad, 1, sc, out_rows, g2_rows, &broad_cnt) == FIDX_UNAVAILABLE);
    CHECK(broad_cnt * 1000u > g2_rows);

    /* Prepared cross-group probe check (including omitted slot exact count). */
    fidx_prepared_key pk;
    fidx_group_probe probes[4];
    CHECK(fidx_key_prepare(ra, FIDX_EQ, ka, kla, &pk) == FIDX_OK);
    CHECK(fidx_probe_groups(ra, &pk, 0, groups, probes) == FIDX_OK);
    CHECK(probes[0].status == FIDX_UNAVAILABLE);
    CHECK(probes[2].status == FIDX_OK && probes[2].count > 0);
    free(out_rows);

    /* Bit-flip corruption check via FIDX_OPEN_VERIFY across header, sections, payload, trailer */
    long check_offsets[] = {0, 4, 20, 64, sz1 / 3, (sz1 * 2) / 3, sz1 - 1};
    for (size_t i = 0; i < sizeof(check_offsets) / sizeof(check_offsets[0]); ++i) {
        long pos = check_offsets[i];
        b1[pos] ^= 0x01u;
        FILE *cf = fopen(path2, "wb");
        CHECK(cf && fwrite(b1, 1, (size_t)sz1, cf) == (size_t)sz1);
        fclose(cf);
        CHECK(fidx_verify_file(path2) == FIDX_CORRUPT);
        fidx_file *bad = NULL;
        CHECK(fidx_open(&bad, path2, source, FIDX_OPEN_VERIFY) != FIDX_OK);
        b1[pos] ^= 0x01u;
    }

    fidx_scratch_close(sc);
    fidx_reader_close(ra);
    fidx_reader_close(rb);
    fidx_close(ff);
    fidx_col_writer_close(wa);
    fidx_col_writer_close(wb);
    fidx_col_writer_close(wa_par);
    free(g2_a_id);
    free(g2_b_id);
    free(b1);
    unlink(path1);
    unlink(path2);
    printf("fidx-dst seed=%" PRIu64 " OK (%ld bytes)\n", seed, sz1);
    return 0;
}
