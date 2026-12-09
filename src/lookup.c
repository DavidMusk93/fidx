#include "internal.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    uint64_t r1_off;
    uint32_t r1_stride; /* Bytes between consecutive 64-row blocks (K * r1_bits * 8 if interleaved) */
    uint32_t run_len;   /* >1 on first group of an interleaved run, 0 on followers, 1 if standalone */
    uint64_t r2_off;
    uint64_t bucket_off;
    fx_ribbon_desc r1;
    fx_ribbon_desc r2;
    uint8_t blk_bits;
    bool exact_pages;
} fx_group_view;

typedef struct {
    char *name;
    fx_pipeline pipeline;
    uint64_t seed;
    fx_group_view *groups;
} fx_col_meta;

struct fidx_file {
    const uint8_t *base;
    size_t map_size;
    uint8_t source[FIDX_SOURCE_BYTES];
    uint32_t group_count;
    uint32_t col_count;
    uint32_t sec_count;
    fidx_section_info *sections;
    const uint32_t *rows;
    fx_col_meta *cols;
    const uint8_t *page_map;
    size_t page_map_size;
};

struct fidx_reader {
    const fidx_file *file;
    const fx_col_meta *col;
};

fidx_status fidx_verify_file(const char *path)
{
    if (!path || !*path) return FIDX_INVALID;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < FX_HEADER_BYTES + FX_CRC_BYTES) {
        close(fd); return FIDX_CORRUPT;
    }
    size_t fsize = (size_t)st.st_size;
    void *m = mmap(NULL, fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return FIDX_IO;
    /* Disable 128 KB sequential readahead: Ribbon probes 240 B (1 OS page) per RG. */
    (void)posix_madvise(m, fsize, POSIX_MADV_RANDOM);
    const uint8_t *p = (const uint8_t *)m;
    bool ok = (memcmp(p, FIDX_MAGIC, 4) == 0 &&
               fx_u32(p + 4) == FIDX_VERSION &&
               fx_u64(p + 48) == (uint64_t)(fsize - FX_CRC_BYTES) &&
               fx_crc32c(0, p, fsize - FX_CRC_BYTES) == fx_u32(p + fsize - FX_CRC_BYTES));
    munmap(m, fsize);
    return ok ? FIDX_OK : FIDX_CORRUPT;
}

static const fidx_section_info *find_section(const fidx_file *f, uint32_t type)
{
    for (uint32_t i = 0; i < f->sec_count; ++i)
        if (f->sections[i].type == type) return &f->sections[i];
    return NULL;
}

fidx_status fidx_open(fidx_file **out, const char *path,
                      const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !*path || !source || (flags != FIDX_OPEN_FAST && flags != FIDX_OPEN_VERIFY))
        return FIDX_INVALID;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < FX_HEADER_BYTES + FX_CRC_BYTES) {
        close(fd); return FIDX_CORRUPT;
    }
    size_t fsize = (size_t)st.st_size;
    void *m = mmap(NULL, fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return FIDX_IO;
    /* Disable 128 KB sequential readahead: Ribbon probes 240 B (1 OS page) per RG. */
    (void)posix_madvise(m, fsize, POSIX_MADV_RANDOM);

    const uint8_t *p = (const uint8_t *)m;
    size_t body = fsize - FX_CRC_BYTES;
    if (memcmp(p, FIDX_MAGIC, 4) != 0 || fx_u32(p + 4) != FIDX_VERSION ||
        fx_u32(p + 8) != 0u || fx_u64(p + 48) != (uint64_t)body) {
        munmap(m, fsize); return FIDX_CORRUPT;
    }
    if (flags == FIDX_OPEN_VERIFY && fx_crc32c(0, p, body) != fx_u32(p + body)) {
        munmap(m, fsize); return FIDX_CORRUPT;
    }
    if (memcmp(p + 16, source, FIDX_SOURCE_BYTES) != 0) {
        munmap(m, fsize); return FIDX_MISMATCH;
    }

    uint32_t sc = fx_u32(p + 12), gc = fx_u32(p + 56), cc = fx_u32(p + 60);
    if (!sc || sc > 256u || gc > FIDX_MAX_GROUPS || !cc || cc > FIDX_MAX_COLUMNS ||
        FX_HEADER_BYTES + (uint64_t)sc * FX_SEC_ENTRY > body) {
        munmap(m, fsize); return FIDX_CORRUPT;
    }

    fidx_file *f = calloc(1, sizeof(*f));
    if (!f) { munmap(m, fsize); return FIDX_NOMEM; }
    f->base = p;
    f->map_size = fsize;
    memcpy(f->source, source, FIDX_SOURCE_BYTES);
    f->group_count = gc;
    f->col_count = cc;
    f->sec_count = sc;
    f->sections = malloc((size_t)sc * sizeof(*f->sections));
    f->cols = calloc(cc, sizeof(*f->cols));
    if (!f->sections || !f->cols) { fidx_close(f); return FIDX_NOMEM; }

    for (uint32_t i = 0; i < sc; ++i) {
        const uint8_t *e = p + FX_HEADER_BYTES + (size_t)i * FX_SEC_ENTRY;
        f->sections[i].type   = fx_u32(e + 0);
        f->sections[i].flags  = fx_u32(e + 4);
        f->sections[i].offset = fx_u64(e + 8);
        f->sections[i].size   = fx_u64(e + 16);
        if (f->sections[i].offset > body || f->sections[i].size > body - f->sections[i].offset) {
            fidx_close(f); return FIDX_CORRUPT;
        }
    }

    const fidx_section_info *s_rows = find_section(f, FIDX_SEC_ROWS);
    const fidx_section_info *s_cols = find_section(f, FIDX_SEC_COLUMNS);
    const fidx_section_info *s_r1   = find_section(f, FIDX_SEC_RIBBON1);
    const fidx_section_info *s_r2   = find_section(f, FIDX_SEC_RIBBON2);
    const fidx_section_info *s_bkts = find_section(f, FIDX_SEC_BUCKETS);
    const fidx_section_info *s_pmap = find_section(f, FIDX_SEC_PAGE_MAP);
    if (!s_rows || !s_cols || !s_r1 || !s_r2 || s_rows->size != (uint64_t)gc * 4u) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    f->rows = (const uint32_t *)(const void *)(p + s_rows->offset);
    if (s_pmap) { f->page_map = p + s_pmap->offset; f->page_map_size = (size_t)s_pmap->size; }

    const uint8_t *cp = p + s_cols->offset, *cend = cp + s_cols->size;
    uint64_t r1_off = s_r1->offset, r2_off = s_r2->offset;
    uint64_t r1_end = s_r1->offset + s_r1->size;
    uint64_t r2_end = s_r2->offset + s_r2->size;
    uint64_t bk_off = s_bkts ? s_bkts->offset : 0u;
    uint64_t bk_end = s_bkts ? s_bkts->offset + s_bkts->size : 0u;

    for (uint32_t c = 0; c < cc; ++c) {
        if ((size_t)(cend - cp) < FX_COL_PREFIX) { fidx_close(f); return FIDX_CORRUPT; }
        uint64_t seed = fx_u64(cp + 0);
        uint16_t nlen = fx_u16(cp + 8), plen = fx_u16(cp + 10);
        cp += FX_COL_PREFIX;
        size_t need = (size_t)nlen + plen + (size_t)gc * FX_GROUP_DESC;
        if (!nlen || nlen > FX_COLUMN_MAX || !plen || plen > FX_PIPE_MAX ||
            (size_t)(cend - cp) < need) {
            fidx_close(f); return FIDX_CORRUPT;
        }
        char pipe_buf[FX_PIPE_MAX + 1];
        memcpy(pipe_buf, cp + nlen, plen);
        pipe_buf[plen] = '\0';
        fx_pipeline pipe;
        if (!fx_parse_pipeline(pipe_buf, &pipe)) { fidx_close(f); return FIDX_CORRUPT; }

        f->cols[c].name = malloc((size_t)nlen + 1u);
        f->cols[c].groups = gc ? malloc((size_t)gc * sizeof(*f->cols[c].groups)) : NULL;
        if (!f->cols[c].name || (gc && !f->cols[c].groups)) { fidx_close(f); return FIDX_NOMEM; }
        memcpy(f->cols[c].name, cp, nlen);
        f->cols[c].name[nlen] = '\0';
        f->cols[c].pipeline = pipe;
        f->cols[c].seed = seed;
        cp += nlen + plen;

        for (uint32_t g = 0; g < gc;) {
            uint32_t r1_nb = fx_u32(cp + 0), r1_sb = fx_u32(cp + 4);
            uint8_t bb = (uint8_t)(r1_sb >> 24);
            bool is_interleaved = (r1_sb & FX_FLAG_INTERLEAVED) != 0u;
            fx_ribbon_desc d1 = {r1_nb, r1_sb & FX_SEED_MASK};
            if ((bb != 0u && (bb < 2u || bb > 6u)) || (d1.nblocks && d1.nblocks < 2u)) {
                fidx_close(f); return FIDX_CORRUPT;
            }
            uint32_t run = 1u;
            if (is_interleaved && d1.nblocks >= 2u) {
                while (g + run < gc) {
                    const uint8_t *np = cp + (size_t)run * FX_GROUP_DESC;
                    uint32_t n_nb = fx_u32(np + 0), n_sb = fx_u32(np + 4);
                    if ((n_sb & FX_FLAG_INTERLEAVED) == 0u ||
                        n_nb != d1.nblocks ||
                        (uint8_t)(n_sb >> 24) != bb ||
                        (n_sb & FX_SEED_MASK) != d1.seed)
                        break;
                    ++run;
                }
            }
            uint32_t blk_bytes = fx_r1_bits(bb) * 8u;
            uint64_t b1_each = fx_ribbon_bytes(d1.nblocks, fx_r1_bits(bb));
            uint64_t b1_run = (uint64_t)run * b1_each;
            if (b1_run > r1_end - r1_off) { fidx_close(f); return FIDX_CORRUPT; }

            uint64_t run_base = r1_off;
            for (uint32_t k = 0; k < run; ++k) {
                uint32_t k_sb = fx_u32(cp + 4);
                bool ex_pages = (k_sb & FX_FLAG_EXACT_PAGES) != 0u;
                fx_ribbon_desc d2 = {fx_u32(cp + 8), fx_u32(cp + 12)};
                cp += FX_GROUP_DESC;
                if (d2.nblocks && (d2.nblocks < 2u || bb == 0u)) {
                    fidx_close(f); return FIDX_CORRUPT;
                }
                if (ex_pages && bb == 0u) { fidx_close(f); return FIDX_CORRUPT; }
                uint64_t b2 = fx_ribbon_bytes(d2.nblocks, fx_r2_bits(bb));
                uint64_t bk = ex_pages ? (uint64_t)fx_num_buckets(bb) * 4u : 0u;
                if (b2 > r2_end - r2_off || bk > bk_end - bk_off) {
                    fidx_close(f); return FIDX_CORRUPT;
                }
                f->cols[c].groups[g + k] = (fx_group_view){
                    .r1_off = run_base + (uint64_t)k * blk_bytes,
                    .r1_stride = run * blk_bytes,
                    .run_len = (k == 0u) ? run : 0u,
                    .r2_off = r2_off,
                    .bucket_off = bk_off,
                    .r1 = d1,
                    .r2 = d2,
                    .blk_bits = bb,
                    .exact_pages = ex_pages
                };
                r2_off += b2;
                bk_off += bk;
            }
            r1_off += b1_run;
            g += run;
        }
    }
    if (cp != cend || r1_off != r1_end || r2_off != r2_end || bk_off != bk_end) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    *out = f;
    return FIDX_OK;
}

void fidx_close(fidx_file *f)
{
    if (!f) return;
    if (f->cols) {
        for (uint32_t c = 0; c < f->col_count; ++c) {
            free(f->cols[c].name);
            free(f->cols[c].groups);
        }
        free(f->cols);
    }
    free(f->sections);
    if (f->base) munmap((void *)(uintptr_t)f->base, f->map_size);
    free(f);
}

uint32_t fidx_group_count(const fidx_file *f) { return f ? f->group_count : 0u; }
uint32_t fidx_group_row_count(const fidx_file *f, uint32_t group)
{
    return (f && group < f->group_count) ? f->rows[group] : 0u;
}
uint32_t fidx_column_count(const fidx_file *f) { return f ? f->col_count : 0u; }
uint32_t fidx_section_count(const fidx_file *f) { return f ? f->sec_count : 0u; }

fidx_status fidx_section_get(const fidx_file *f, uint32_t index, fidx_section_info *out)
{
    if (!f || !out || index >= f->sec_count) return FIDX_INVALID;
    *out = f->sections[index];
    return FIDX_OK;
}

fidx_status fidx_page_map_copy(const fidx_file *f, void *out_buf, size_t out_cap, size_t *out_size)
{
    if (!f || !out_size || (!out_buf && out_cap)) return FIDX_INVALID;
    *out_size = 0;
    if (!f->page_map) return FIDX_UNAVAILABLE;
    *out_size = f->page_map_size;
    if (out_cap < f->page_map_size) return FIDX_NOMEM;
    if (f->page_map_size) memcpy(out_buf, f->page_map, f->page_map_size);
    return FIDX_OK;
}

fidx_status fidx_column(const fidx_file *f, const char *column, fidx_reader **out)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!f || !column || !*column) return FIDX_INVALID;
    uint32_t lo = 0, hi = f->col_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        int cmp = strcmp(f->cols[mid].name, column);
        if (cmp == 0) {
            fidx_reader *r = malloc(sizeof(*r));
            if (!r) return FIDX_NOMEM;
            r->file = f; r->col = &f->cols[mid];
            *out = r;
            return FIDX_OK;
        }
        if (cmp < 0) lo = mid + 1u; else hi = mid;
    }
    return FIDX_MISMATCH;
}

void fidx_reader_close(fidx_reader *r) { free(r); }

static inline uint64_t ribbon_plane(const uint8_t *b0, const uint8_t *b1, const uint8_t *b2,
                                    uint32_t j, unsigned sh, unsigned rsh,
                                    uint64_t clo, uint64_t chi)
{
    uint64_t w0 = fx_u64(b0 + (size_t)j * 8u);
    uint64_t w1 = fx_u64(b1 + (size_t)j * 8u);
    uint64_t w2 = fx_u64(b2 + (size_t)j * 8u);
    uint64_t wlo = (w0 >> sh) | ((w1 << 1) << rsh);
    uint64_t whi = (w1 >> sh) | ((w2 << 1) << rsh);
    return (uint64_t)__builtin_parityll((wlo & clo) ^ (whi & chi));
}

/* Generic 1-OS-page 128-bit Ribbon query for RIBBON2 (r_bits in 4..64). */
static inline uint64_t ribbon_query(const uint8_t *base, const fx_ribbon_desc *d,
                                    uint32_t r_bits, uint64_t hash)
{
    uint32_t s;
    uint64_t clo, chi;
    fx_ribbon_row(hash, d->seed, d->nblocks, &s, &clo, &chi);
    uint32_t b = s >> 6;
    unsigned sh = s & 63u;
    unsigned rsh = 63u - sh;
    size_t step = (size_t)r_bits * 8u;
    const uint8_t *b0 = base + (size_t)b * step;
    const uint8_t *b1 = b0 + step;
    const uint8_t *b2 = b1 + step;
    uint64_t out = 0;
    for (uint32_t j = 0; j < r_bits; ++j)
        out |= (ribbon_plane(b0, b1, b2, j, sh, rsh, clo, chi) << j);
    return out;
}

static uint64_t exact_buckets_to_mask63(const fidx_reader *r, uint32_t group, uint64_t bmask)
{
    const fx_group_view *gv = &r->col->groups[group];
    uint32_t rows = r->file->rows[group];
    uint32_t B = fx_num_buckets(gv->blk_bits);
    const uint8_t *bp = r->file->base + gv->bucket_off;
    uint64_t m63 = 0;
    while (bmask) {
        uint32_t bk = (uint32_t)__builtin_ctzll(bmask);
        bmask &= bmask - 1u;
        if (bk >= B) continue;
        uint32_t s = bk ? fx_u32(bp + (size_t)(bk - 1u) * 4u) : 0u;
        uint32_t e = fx_u32(bp + (size_t)bk * 4u);
        if (s >= e || s >= rows) continue;
        if (e > rows) e = rows;
        uint32_t f0 = (uint32_t)(((uint64_t)s * FIDX_BLOCKS) / rows);
        uint32_t f1 = (uint32_t)(((uint64_t)(e - 1u) * FIDX_BLOCKS) / rows);
        uint32_t span = f1 - f0 + 1u;
        m63 |= (span >= FIDX_BLOCKS) ? FX_ALL_BLOCKS : (((UINT64_C(1) << span) - UINT64_C(1)) << f0);
    }
    return m63 & FX_ALL_BLOCKS;
}

/* Factorized early-abort 1-OS-page 128-bit Ribbon probe.
 * When canonical63 is false and gv->exact_pages is true, returns exact B-bit bucket mask
 * for fidx_emit_ranges(); otherwise returns canonical 63-bit uniform mask. */
static uint64_t probe_group_mask(const fidx_reader *r, uint32_t group, uint64_t hash,
                                 bool canonical63)
{
    const fx_group_view *gv = &r->col->groups[group];
    if (!gv->r1.nblocks) return 0u;

    uint8_t bb = gv->blk_bits;
    uint32_t fp_bits = fx_fp_bits(bb);
    uint16_t want_fp = fx_fp(hash, fp_bits);

    uint32_t s;
    uint64_t clo, chi;
    fx_ribbon_row(hash, gv->r1.seed, gv->r1.nblocks, &s, &clo, &chi);
    uint32_t b = s >> 6;
    unsigned sh = s & 63u;
    unsigned rsh = 63u - sh;
    const uint8_t *b0 = r->file->base + gv->r1_off + (size_t)b * gv->r1_stride;
    const uint8_t *b1 = b0 + gv->r1_stride;
    const uint8_t *b2 = b1 + gv->r1_stride;

    /* Stage 1: top 4 fp planes (rejects 93.75% of misses in 4 POPCNTs). */
    uint32_t hi4 = 0;
    for (uint32_t k = 0; k < 4u; ++k)
        hi4 |= (uint32_t)(ribbon_plane(b0, b1, b2, bb + fp_bits - 4u + k, sh, rsh, clo, chi) << k);
    if (hi4 != ((uint32_t)want_fp >> (fp_bits - 4u))) return 0u;

    /* Stage 2: remaining fp planes (rejects 99.6%-99.8% before touching blk_bits). */
    uint32_t lo_n = fp_bits - 4u;
    uint32_t lofp = 0;
    for (uint32_t k = 0; k < lo_n; ++k)
        lofp |= (uint32_t)(ribbon_plane(b0, b1, b2, bb + k, sh, rsh, clo, chi) << k);
    if (lofp != ((uint32_t)want_fp & ((1u << lo_n) - 1u))) return 0u;

    if (bb == 0u) return FX_ALL_BLOCKS;

    /* Stage 3: decode blk_bits tag (only executed on actual hits!). */
    uint32_t tag = 0;
    for (uint32_t k = 0; k < bb; ++k)
        tag |= (uint32_t)(ribbon_plane(b0, b1, b2, k, sh, rsh, clo, chi) << k);

    uint32_t B = fx_num_buckets(bb);
    uint64_t all_B = (UINT64_C(1) << B) - UINT64_C(1);
    uint64_t bmask = 0;
    if (__builtin_expect(tag < B, 1)) {
        bmask = UINT64_C(1) << tag;
    } else {
        /* Escape tag (tag == B): check RIBBON2 (multi-bucket or hot key). */
        if (!gv->r2.nblocks) return 0u;
        uint64_t v = ribbon_query(r->file->base + gv->r2_off, &gv->r2, fx_r2_bits(bb), hash);
        uint64_t fp1_ok = -(uint64_t)(((v >> B) & UINT64_C(1)) == fx_fp1(hash));
        bmask = fp1_ok & v & all_B;
        if (!bmask) return 0u;
        if (bmask == all_B) return FX_ALL_BLOCKS;
    }

    if (gv->exact_pages)
        return canonical63 ? exact_buckets_to_mask63(r, group, bmask) : bmask;
    if (B == FIDX_BLOCKS) return bmask;

    uint64_t m63 = 0;
    while (bmask) {
        uint32_t bk = (uint32_t)__builtin_ctzll(bmask);
        bmask &= bmask - 1u;
        m63 |= fx_bucket_to_mask63(bk, B);
    }
    return m63;
}

fidx_status fidx_lookup_blocks(const fidx_reader *r, uint32_t group, uint32_t group_rows,
                               fidx_predicate predicate, const void *key, size_t key_size,
                               uint64_t *out_mask)
{
    if (!out_mask) return FIDX_INVALID;
    *out_mask = 0u;
    if (!r || (!key && key_size)) return FIDX_INVALID;
    if (group >= r->file->group_count || r->file->rows[group] != group_rows) return FIDX_MISMATCH;
    if (group_rows < FIDX_MIN_ROWS || !fx_supports(r->col->pipeline, predicate, key_size))
        return FIDX_UNAVAILABLE;

    uint64_t hash = fx_hash(key, key_size, r->col->pipeline, r->col->seed);
    uint64_t mask = probe_group_mask(r, group, hash, false);
    *out_mask = mask;
    if (mask == FX_ALL_BLOCKS) return FIDX_UNAVAILABLE;
    return FIDX_OK;
}

fidx_status fidx_and_blocks(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                            size_t term_count, uint64_t *out_mask)
{
    if (!out_mask) return FIDX_INVALID;
    *out_mask = 0u;
    if (!terms && term_count) return FIDX_INVALID;

    const uint8_t *source = NULL;
    uint64_t acc = FX_ALL_BLOCKS;
    bool narrowed = false;

    for (size_t i = 0; i < term_count; ++i) {
        const fidx_term *t = &terms[i];
        if (!t->index) continue;
        if (source && memcmp(source, t->index->file->source, FIDX_SOURCE_BYTES) != 0)
            return FIDX_MISMATCH;
        source = t->index->file->source;
        if (group >= t->index->file->group_count || t->index->file->rows[group] != group_rows)
            return FIDX_MISMATCH;
        if (group_rows < FIDX_MIN_ROWS || !fx_supports(t->index->col->pipeline, t->predicate, t->key_size))
            continue;

        uint64_t hash = fx_hash(t->key, t->key_size, t->index->col->pipeline, t->index->col->seed);
        uint64_t m = probe_group_mask(t->index, group, hash, true);
        narrowed = true;
        acc &= m;
        if (!acc) { *out_mask = 0u; return FIDX_OK; } /* Short-circuit empty! */
    }

    if (!narrowed) return FIDX_UNAVAILABLE;
    *out_mask = acc;
    /* Above 50% of blocks (31/62), sequential scan wins over random page seeks. */
    if (__builtin_popcountll(acc) > 31) return FIDX_UNAVAILABLE;
    return FIDX_OK;
}

fidx_status fidx_key_prepare(const fidx_reader *r, fidx_predicate predicate,
                             const void *key, size_t key_size, fidx_prepared_key *out)
{
    if (!r || !out || (!key && key_size)) return FIDX_INVALID;
    *out = (fidx_prepared_key){
        .reader = r,
        .hash = fx_hash(key, key_size, r->col->pipeline, r->col->seed),
        .size = key_size,
        .predicate = predicate
    };
    return FIDX_OK;
}

fidx_status fidx_probe_groups(const fidx_reader *r, const fidx_prepared_key *key,
                              uint32_t first_group, uint32_t count, uint64_t *out_masks)
{
    if (!r || !key || key->reader != r || (count && !out_masks)) return FIDX_INVALID;
    if (first_group > r->file->group_count || count > r->file->group_count - first_group)
        return FIDX_MISMATCH;
    bool sup = fx_supports(r->col->pipeline, key->predicate, key->size);
    if (!sup) {
        for (uint32_t i = 0; i < count; ++i) out_masks[i] = FX_ALL_BLOCKS;
        return FIDX_OK;
    }

    /* Single-threaded async kernel prefetch:
     * - Interleaved runs of K RGs share 1 contiguous stripe (2 * K * blk_bytes ~ 3.6 KB = 1 OS page!)
     *   so 1 single POSIX_MADV_WILLNEED prefetches ALL K RGs at once!
     * - Small columns (<=256 KiB total) also use 1 single WILLNEED. */
    if (count > 1u) {
        const fx_group_view *first_gv = &r->col->groups[first_group];
        const fx_group_view *last_gv  = &r->col->groups[first_group + count - 1u];
        uint64_t last_end = last_gv->r1_off + (uint64_t)(last_gv->r1.nblocks + 1u) * last_gv->r1_stride;
        if (last_end > first_gv->r1_off && last_end - first_gv->r1_off <= 262144u) {
            uintptr_t pstart = (uintptr_t)(r->file->base + first_gv->r1_off) & ~(uintptr_t)4095u;
            uintptr_t pend   = ((uintptr_t)(r->file->base + last_end) + 4095u) & ~(uintptr_t)4095u;
            (void)posix_madvise((void *)pstart, (size_t)(pend - pstart), POSIX_MADV_WILLNEED);
        } else {
            for (uint32_t i = 0; i < count;) {
                uint32_t g = first_group + i;
                const fx_group_view *gv = &r->col->groups[g];
                uint32_t step = (gv->run_len > 1u && i + gv->run_len <= count) ? gv->run_len : 1u;
                if (r->file->rows[g] >= FIDX_MIN_ROWS && gv->r1.nblocks) {
                    uint32_t s;
                    uint64_t clo, chi;
                    fx_ribbon_row(key->hash, gv->r1.seed, gv->r1.nblocks, &s, &clo, &chi);
                    uintptr_t addr = (uintptr_t)(r->file->base + gv->r1_off +
                                                 (size_t)(s >> 6) * gv->r1_stride);
                    size_t win = 3u * (size_t)gv->r1_stride;
                    uintptr_t pstart = addr & ~(uintptr_t)4095u;
                    uintptr_t pend = (addr + win + 4095u) & ~(uintptr_t)4095u;
                    (void)posix_madvise((void *)pstart, (size_t)(pend - pstart), POSIX_MADV_WILLNEED);
                }
                i += step;
            }
        }
    }

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t g = first_group + i;
        if (r->file->rows[g] < FIDX_MIN_ROWS) out_masks[i] = FX_ALL_BLOCKS;
        else out_masks[i] = probe_group_mask(r, g, key->hash, false);
    }
    return FIDX_OK;
}

void fidx_block_row_range(uint32_t group_rows, uint32_t block,
                          uint32_t *start_row, uint32_t *end_row)
{
    if (block >= FIDX_BLOCKS) { *start_row = *end_row = group_rows; return; }
    *start_row = (uint32_t)(((uint64_t)block * group_rows + FIDX_BLOCKS - 1u) / FIDX_BLOCKS);
    uint32_t nxt = (uint32_t)(((uint64_t)(block + 1u) * group_rows + FIDX_BLOCKS - 1u) / FIDX_BLOCKS);
    *end_row = nxt > group_rows ? group_rows : nxt;
}

static uint32_t emit_uniform_ranges(uint32_t group_rows, uint64_t block_mask,
                                    fidx_range_emit_fn emit, void *ctx)
{
    uint64_t m = block_mask & FX_ALL_BLOCKS;
    uint32_t emitted = 0;
    while (m) {
        uint32_t b0 = (uint32_t)__builtin_ctzll(m);
        uint32_t b1 = b0;
        while (b1 + 1u < FIDX_BLOCKS && ((m >> (b1 + 1u)) & 1u)) ++b1;
        uint32_t s0, e0, s1, e1;
        fidx_block_row_range(group_rows, b0, &s0, &e0);
        fidx_block_row_range(group_rows, b1, &s1, &e1);
        ++emitted;
        if (emit && !emit(ctx, s0, e1)) break;
        /* Clear bits b0..b1 */
        uint64_t span = (b1 - b0 + 1u == 64u) ? UINT64_MAX : (((UINT64_C(1) << (b1 - b0 + 1u)) - 1u) << b0);
        m &= ~span;
    }
    return emitted;
}

uint32_t fidx_emit_ranges(const fidx_reader *r, uint32_t group, uint32_t group_rows,
                          uint64_t block_mask, fidx_range_emit_fn emit, void *ctx)
{
    if (!r) return emit_uniform_ranges(group_rows, block_mask, emit, ctx);
    if (group >= r->file->group_count) return 0u;
    const fx_group_view *gv = &r->col->groups[group];
    uint32_t rows = r->file->rows[group];
    if (!gv->exact_pages || block_mask == FX_ALL_BLOCKS)
        return emit_uniform_ranges(rows, block_mask, emit, ctx);

    uint32_t B = fx_num_buckets(gv->blk_bits);
    const uint8_t *bp = r->file->base + gv->bucket_off;
    uint64_t m = block_mask & ((UINT64_C(1) << B) - UINT64_C(1));
    uint32_t emitted = 0;
    while (m) {
        uint32_t b0 = (uint32_t)__builtin_ctzll(m);
        uint32_t b1 = b0;
        while (b1 + 1u < B && ((m >> (b1 + 1u)) & 1u)) ++b1;
        uint32_t s0 = b0 ? fx_u32(bp + (size_t)(b0 - 1u) * 4u) : 0u;
        uint32_t e1 = fx_u32(bp + (size_t)b1 * 4u);
        if (e1 > rows) e1 = rows;
        if (s0 < e1) {
            ++emitted;
            if (emit && !emit(ctx, s0, e1)) break;
        }
        uint64_t span = (b1 - b0 + 1u == 64u) ? UINT64_MAX : (((UINT64_C(1) << (b1 - b0 + 1u)) - 1u) << b0);
        m &= ~span;
    }
    return emitted;
}
