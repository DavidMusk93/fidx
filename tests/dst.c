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

typedef struct {
    uint32_t target_row;
    bool covered;
} range_chk;

static bool check_range_cb(void *ctx, uint32_t s, uint32_t e)
{
    range_chk *c = (range_chk *)ctx;
    if (c->target_row >= s && c->target_row < e) c->covered = true;
    return true;
}

int main(int argc, char **argv)
{
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 10) : 42u;
    uint64_t rng = seed;

    const uint32_t groups = 4;
    const uint32_t group_rows[4] = {512, 4096, 8192, 16384};
    uint8_t source[FIDX_SOURCE_BYTES];
    for (unsigned i = 0; i < FIDX_SOURCE_BYTES; ++i) source[i] = (uint8_t)rng_next(&rng);

    fidx_col_writer *wa = NULL, *wb = NULL, *wa_par = NULL;
    CHECK(fidx_col_writer_open(&wa, "col_a", "h(r)", seed, groups, group_rows) == FIDX_OK);
    CHECK(fidx_col_writer_open(&wb, "col_b", "h(sub(r, 0, 7))", seed ^ 0x1234u, groups, group_rows) == FIDX_OK);
    CHECK(fidx_col_writer_open(&wa_par, "col_a", "h(r)", seed, groups, group_rows) == FIDX_OK);

    CHECK(fidx_col_writer_skip(wa) == FIDX_OK);
    CHECK(fidx_col_writer_skip(wb) == FIDX_OK);
    CHECK(fidx_col_writer_skip(wa_par) == FIDX_OK);

    uint32_t g2_rows = group_rows[2];
    uint32_t *g2_a_id = malloc(g2_rows * sizeof(*g2_a_id));
    uint32_t *g2_b_id = malloc(g2_rows * sizeof(*g2_b_id));
    CHECK(g2_a_id && g2_b_id);

    for (uint32_t g = 1; g < groups; ++g) {
        uint32_t n = group_rows[g];
        CHECK(fidx_col_writer_begin(wa) == FIDX_OK);
        CHECK(fidx_col_writer_begin(wb) == FIDX_OK);

        int32_t *offs = malloc((size_t)(n + 1) * sizeof(*offs));
        uint8_t *valid = calloc((n + 7u) / 8u, 1);
        fx_buf data = {0};
        CHECK(offs && valid);
        offs[0] = 0;

        for (uint32_t r = 0; r < n; ++r) {
            uint64_t x = rng_next(&rng);
            uint32_t aid, bid;
            if ((x & 31u) == 0u) aid = UINT32_MAX;
            else if ((x & 15u) == 1u) aid = 1u; /* hot key spanning >31 blocks */
            else if ((x & 255u) == 2u) aid = 2u; /* multi-block key */
            else aid = 1000u + r; /* single-block unique key */

            if ((x & 127u) == 0u) bid = 2u;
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

        free(offs); free(valid); fx_buf_free(&data);
    }

    char path1[128], path2[128];
    snprintf(path1, sizeof(path1), "/tmp/fidx_dst_%" PRIu64 "_1.fidx", seed);
    snprintf(path2, sizeof(path2), "/tmp/fidx_dst_%" PRIu64 "_2.fidx", seed);

    const uint8_t sample_pmap[24] = "PMAP-EMBEDDED-TEST-BYTES";
    fidx_col_writer *cols1[2] = {wb, wa};
    fidx_col_writer *cols2[2] = {wa_par, wb};
    CHECK(fidx_publish(path1, source, cols1, 2, sample_pmap, sizeof(sample_pmap)) == FIDX_OK);
    CHECK(fidx_publish(path2, source, cols2, 2, sample_pmap, sizeof(sample_pmap)) == FIDX_OK);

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
    fclose(f1); fclose(f2); free(b2);

    CHECK(fidx_verify_file(path1) == FIDX_OK);
    fidx_file *ff = NULL;
    CHECK(fidx_open(&ff, path1, source, FIDX_OPEN_VERIFY) == FIDX_OK);
    CHECK(fidx_group_count(ff) == groups);
    CHECK(fidx_group_row_count(ff, 2) == g2_rows);
    CHECK(fidx_column_count(ff) == 2u);
    CHECK(fidx_section_count(ff) == 5u);

    uint8_t pm_buf[64];
    size_t pmsz = 0;
    CHECK(fidx_page_map_copy(ff, pm_buf, sizeof(pm_buf), &pmsz) == FIDX_OK);
    CHECK(pmsz == sizeof(sample_pmap) && memcmp(pm_buf, sample_pmap, pmsz) == 0);

    fidx_reader *ra = NULL, *rb = NULL, *rbad = NULL;
    CHECK(fidx_column(ff, "col_a", &ra) == FIDX_OK);
    CHECK(fidx_column(ff, "col_b", &rb) == FIDX_OK);
    CHECK(fidx_column(ff, "nonexistent", &rbad) == FIDX_MISMATCH);

    /* Verify 100% zero false negatives on all test keys + exact range emission. */
    uint32_t test_ids[] = {999999u, 2u, 1000u + 77u, 1u};
    for (size_t t = 0; t < sizeof(test_ids) / sizeof(test_ids[0]); ++t) {
        char kbuf[64];
        size_t klen = 0;
        build_test_key(kbuf, &klen, test_ids[t], seed);
        uint64_t mask = 0;
        fidx_status st = fidx_lookup_blocks(ra, 2, g2_rows, FIDX_EQ, kbuf, klen, &mask);
        if (test_ids[t] == 1u) {
            CHECK(st == FIDX_UNAVAILABLE && mask == FX_ALL_BLOCKS);
        } else {
            CHECK(st == FIDX_OK || (st == FIDX_UNAVAILABLE && mask == FX_ALL_BLOCKS));
            for (uint32_t r = 0; r < g2_rows; ++r) {
                if (g2_a_id[r] != test_ids[t]) continue;
                range_chk rc = {r, false};
                fidx_emit_ranges(ra, 2, g2_rows, mask, check_range_cb, &rc);
                CHECK(rc.covered);
            }
        }
    }

    /* Multi-column AND (bitwise & in 1 cycle) */
    char ka[64], kb[64];
    size_t kla = 0, klb = 0;
    build_test_key(ka, &kla, 2u, seed);
    build_test_key(kb, &klb, 2u, seed ^ 7u);
    fidx_term terms[2] = {{ra, FIDX_EQ, ka, kla}, {rb, FIDX_PREFIX, kb, 7u}};
    uint64_t and_mask = 0;
    fidx_status ast = fidx_and_blocks(2, g2_rows, terms, 2, &and_mask);
    CHECK(ast == FIDX_OK || ast == FIDX_UNAVAILABLE);
    for (uint32_t r = 0; r < g2_rows; ++r) {
        if (g2_a_id[r] == 2u && g2_b_id[r] == 2u) {
            range_chk rc = {r, false};
            fidx_emit_ranges(NULL, 2, g2_rows, and_mask, check_range_cb, &rc);
            CHECK(rc.covered);
        }
    }

    /* Cross-group probe */
    fidx_prepared_key pk;
    uint64_t pmasks[4];
    CHECK(fidx_key_prepare(ra, FIDX_EQ, ka, kla, &pk) == FIDX_OK);
    CHECK(fidx_probe_groups(ra, &pk, 0, groups, pmasks) == FIDX_OK);
    CHECK(pmasks[0] == FX_ALL_BLOCKS);

    /* Bit-flip corruption check */
    long check_offsets[] = {0, 4, 20, 64, sz1 / 2, sz1 - 1};
    for (size_t i = 0; i < sizeof(check_offsets) / sizeof(check_offsets[0]); ++i) {
        long pos = check_offsets[i];
        b1[pos] ^= 0x01u;
        FILE *cf = fopen(path2, "wb");
        CHECK(cf && fwrite(b1, 1, (size_t)sz1, cf) == (size_t)sz1);
        fclose(cf);
        CHECK(fidx_verify_file(path2) == FIDX_CORRUPT);
        b1[pos] ^= 0x01u;
    }

    /* Exact-page BUCKETS + sticky cohort interleaving + cross-column AND test */
    {
        uint32_t eg_rows[4] = {4096, 4096, 4096, 4096};
        uint32_t page_ends[6] = {120, 400, 1500, 2900, 3950, 4096}; /* uneven pages! */
        fidx_col_writer *we = NULL, *wu = NULL;
        CHECK(fidx_col_writer_open(&we, "exact_col", "h(r)", seed ^ 0x99u, 4, eg_rows) == FIDX_OK);
        CHECK(fidx_col_writer_open(&wu, "unif_col",  "h(r)", seed ^ 0xAAu, 4, eg_rows) == FIDX_OK);
        for (uint32_t g = 0; g < 4; ++g) {
            CHECK(fidx_col_writer_begin(we) == FIDX_OK);
            CHECK(fidx_col_writer_set_pages(we, page_ends, 6) == FIDX_OK);
            CHECK(fidx_col_writer_begin(wu) == FIDX_OK);
            uint32_t distinct_target = 3900u + (g * 30u); /* slight jitter across RGs */
            for (uint32_t r = 0; r < 4096u; ++r) {
                char eb[32], ub[32];
                int el = snprintf(eb, sizeof(eb), "e:%u:%u", g, r % distinct_target);
                int ul = snprintf(ub, sizeof(ub), "u:%u:%u", g, r % 1000u);
                CHECK(fidx_col_writer_add(we, eb, (size_t)el) == FIDX_OK);
                CHECK(fidx_col_writer_add(wu, ub, (size_t)ul) == FIDX_OK);
            }
            CHECK(fidx_col_writer_end(we) == FIDX_OK);
            CHECK(fidx_col_writer_end(wu) == FIDX_OK);
        }
        char path3[128];
        snprintf(path3, sizeof(path3), "/tmp/fidx_dst_%" PRIu64 "_3.fidx", seed);
        fidx_col_writer *ecols[2] = {we, wu};
        CHECK(fidx_publish(path3, source, ecols, 2, NULL, 0) == FIDX_OK);
        CHECK(fidx_verify_file(path3) == FIDX_OK);

        fidx_file *ef = NULL;
        fidx_reader *re = NULL, *ru = NULL;
        CHECK(fidx_open(&ef, path3, source, 0) == FIDX_OK);
        CHECK(fidx_column(ef, "exact_col", &re) == FIDX_OK);
        CHECK(fidx_column(ef, "unif_col",  &ru) == FIDX_OK);

        /* Verify every uneven page boundary row is covered by fidx_emit_ranges(re, ...) */
        uint32_t probe_rows[6] = {0, 119, 120, 1499, 2900, 4095};
        for (uint32_t g = 0; g < 4; ++g) {
            uint32_t distinct_target = 3900u + (g * 30u);
            for (size_t p = 0; p < 6; ++p) {
                uint32_t r = probe_rows[p];
                char eb[32];
                int el = snprintf(eb, sizeof(eb), "e:%u:%u", g, r % distinct_target);
                uint64_t m = 0;
                CHECK(fidx_lookup_blocks(re, g, 4096u, FIDX_EQ, eb, (size_t)el, &m) == FIDX_OK);
                range_chk rc = {r, false};
                fidx_emit_ranges(re, g, 4096u, m, check_range_cb, &rc);
                CHECK(rc.covered);

                /* Cross-column AND with uniform column (both fidx_and_blocks & fidx_eval_and exact 2-ptr) */
                char ub[32];
                int ul = snprintf(ub, sizeof(ub), "u:%u:%u", g, r % 1000u);
                fidx_term et[2] = {{re, FIDX_EQ, eb, (size_t)el}, {ru, FIDX_EQ, ub, (size_t)ul}};
                uint64_t am = 0;
                fidx_status ast2 = fidx_and_blocks(g, 4096u, et, 2, &am);
                CHECK(ast2 == FIDX_OK || ast2 == FIDX_UNAVAILABLE);
                range_chk arc = {r, false};
                fidx_emit_ranges(NULL, g, 4096u, am, check_range_cb, &arc);
                CHECK(arc.covered);

                fidx_col_pred ep[2] = {
                    {"exact_col", FIDX_EQ, eb, (size_t)el},
                    {"unif_col",  FIDX_EQ, ub, (size_t)ul}
                };
                fidx_eval_plan *eplan = NULL;
                uint32_t ealive = 0u;
                CHECK(fidx_eval_and(ef, ep, 2, &eplan, &ealive) == FIDX_OK);
                CHECK(ealive >= 1u && fidx_eval_group_alive(eplan, g) == 1);
                range_chk erc = {r, false};
                CHECK(fidx_eval_emit_ranges(eplan, g, check_range_cb, &erc) >= 1u);
                CHECK(erc.covered);
                fidx_eval_plan_close(eplan);
            }
        }
        /* Verify source == NULL trusted open (external metadata cache / catalog mode) */
        fidx_file *tf_null = NULL;
        CHECK(fidx_open(&tf_null, path3, NULL, FIDX_OPEN_FAST) == FIDX_OK);
        fidx_col_stats ecs = {0}, ucs = {0};
        CHECK(fidx_column_stats(tf_null, "exact_col", &ecs) == FIDX_OK);
        CHECK(fidx_column_stats(tf_null, "unif_col", &ucs) == FIDX_OK);
        CHECK(ecs.distinct_est > ucs.distinct_est);
        fidx_close(tf_null);
        const void *ik[2] = {"e:0:0", "e:3:120"};
        size_t il[2] = {5u, 7u};
        fidx_eval_plan *iplan = NULL;
        uint32_t ialive = 0u;
        CHECK(fidx_eval_in(ef, "exact_col", FIDX_EQ, ik, il, 2, &iplan, &ialive) == FIDX_OK);
        CHECK(ialive >= 2u && fidx_eval_group_alive(iplan, 0u) && fidx_eval_group_alive(iplan, 3u));
        fidx_eval_plan_close(iplan);
        fidx_reader_close(re); fidx_reader_close(ru);
        fidx_close(ef);
        fidx_col_writer_close(we); fidx_col_writer_close(wu);
        unlink(path3);
    }

    fidx_reader_close(ra);
    fidx_reader_close(rb);
    fidx_close(ff);
    fidx_col_writer_close(wa);
    fidx_col_writer_close(wb);
    fidx_col_writer_close(wa_par);
    free(g2_a_id); free(g2_b_id); free(b1);
    unlink(path1); unlink(path2);
    printf("fidx-dst seed=%" PRIu64 " OK (%ld bytes)\n", seed, sz1);
    return 0;
}
