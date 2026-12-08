#include "internal.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    uint64_t tag_off;
    uint64_t ref_off;
    uint64_t post_off;
    uint32_t buckets;
    uint32_t flags;
    uint32_t post_bytes;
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

typedef struct {
    const fidx_reader *reader;
    uint32_t ref;
    uint32_t count;
    uint32_t post_bytes;
    const uint8_t *posts;
} fx_and_term;

struct fidx_scratch {
    uint32_t *a;
    uint32_t *b;
    uint32_t cap;
    fx_and_term *terms;
    size_t terms_cap;
};

fidx_status fidx_verify_file(const char *path)
{
    if (!path || !*path) return FIDX_INVALID;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < FX_HEADER_BYTES + FX_CRC_BYTES) {
        close(fd);
        return FIDX_CORRUPT;
    }
    size_t fsize = (size_t)st.st_size;
    void *m = mmap(NULL, fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return FIDX_IO;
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
        close(fd);
        return FIDX_CORRUPT;
    }
    size_t fsize = (size_t)st.st_size;
    void *m = mmap(NULL, fsize, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return FIDX_IO;

    const uint8_t *p = (const uint8_t *)m;
    size_t body = fsize - FX_CRC_BYTES;
    if (memcmp(p, FIDX_MAGIC, 4) != 0 || fx_u32(p + 4) != FIDX_VERSION ||
        fx_u32(p + 8) != 0u || fx_u64(p + 48) != (uint64_t)body) {
        munmap(m, fsize);
        return FIDX_CORRUPT;
    }
    if (flags == FIDX_OPEN_VERIFY && fx_crc32c(0, p, body) != fx_u32(p + body)) {
        munmap(m, fsize);
        return FIDX_CORRUPT;
    }
    if (memcmp(p + 16, source, FIDX_SOURCE_BYTES) != 0) {
        munmap(m, fsize);
        return FIDX_MISMATCH;
    }

    uint32_t sc = fx_u32(p + 12), gc = fx_u32(p + 56), cc = fx_u32(p + 60);
    if (!sc || sc > 256u || gc > FIDX_MAX_GROUPS || !cc || cc > FIDX_MAX_COLUMNS ||
        FX_HEADER_BYTES + (uint64_t)sc * FX_SEC_ENTRY > body) {
        munmap(m, fsize);
        return FIDX_CORRUPT;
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
    const fidx_section_info *s_tags = find_section(f, FIDX_SEC_TAGS);
    const fidx_section_info *s_refs = find_section(f, FIDX_SEC_REFS);
    const fidx_section_info *s_post = find_section(f, FIDX_SEC_POSTINGS);
    const fidx_section_info *s_pmap = find_section(f, FIDX_SEC_PAGE_MAP);
    if (!s_rows || !s_cols || !s_tags || !s_refs || !s_post ||
        s_rows->size != (uint64_t)gc * 4u) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    f->rows = (const uint32_t *)(const void *)(p + s_rows->offset);
    if (s_pmap) { f->page_map = p + s_pmap->offset; f->page_map_size = (size_t)s_pmap->size; }

    const uint8_t *cp = p + s_cols->offset, *cend = cp + s_cols->size;
    uint64_t t_off = s_tags->offset, r_off = s_refs->offset, p_off = s_post->offset;
    uint64_t t_end = s_tags->offset + s_tags->size;
    uint64_t r_end = s_refs->offset + s_refs->size;
    uint64_t p_end = s_post->offset + s_post->size;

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

        for (uint32_t g = 0; g < gc; ++g) {
            uint32_t bcnt = fx_u32(cp + 0), gflags = fx_u32(cp + 4), pbytes = fx_u32(cp + 8);
            cp += FX_GROUP_DESC;
            if ((gflags & ~(uint32_t)FX_GFLAG_REF16) != 0u ||
                (bcnt && (bcnt < FX_MIN_BUCKETS || (bcnt & (bcnt - 1u)) != 0u))) {
                fidx_close(f); return FIDX_CORRUPT;
            }
            uint64_t tb = (uint64_t)bcnt * FX_TAG_BLOCK;
            uint64_t rb = (uint64_t)bcnt * ((gflags & FX_GFLAG_REF16) ? FX_REF16_BLOCK : FX_REF32_BLOCK);
            if (tb > t_end - t_off || rb > r_end - r_off || pbytes > p_end - p_off) {
                fidx_close(f); return FIDX_CORRUPT;
            }
            f->cols[c].groups[g] = (fx_group_view){
                .tag_off = t_off, .ref_off = r_off, .post_off = p_off,
                .buckets = bcnt, .flags = gflags, .post_bytes = pbytes
            };
            t_off += tb; r_off += rb; p_off += pbytes;
        }
    }
    if (cp != cend || t_off != t_end || r_off != r_end || p_off != p_end) {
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

fidx_status fidx_scratch_open(fidx_scratch **out)
{
    if (!out) return FIDX_INVALID;
    *out = calloc(1, sizeof(**out));
    return *out ? FIDX_OK : FIDX_NOMEM;
}

fidx_status fidx_scratch_reserve(fidx_scratch *s, uint32_t max_rows, size_t max_terms)
{
    if (!s) return FIDX_INVALID;
    if (max_rows > s->cap) {
        uint32_t *na = malloc((size_t)max_rows * sizeof(*na));
        uint32_t *nb = malloc((size_t)max_rows * sizeof(*nb));
        if (!na || !nb) { free(na); free(nb); return FIDX_NOMEM; }
        free(s->a); free(s->b);
        s->a = na; s->b = nb; s->cap = max_rows;
    }
    if (max_terms > s->terms_cap) {
        fx_and_term *nt = realloc(s->terms, max_terms * sizeof(*nt));
        if (!nt) return FIDX_NOMEM;
        s->terms = nt; s->terms_cap = max_terms;
    }
    return FIDX_OK;
}

void fidx_scratch_close(fidx_scratch *s)
{
    if (!s) return;
    free(s->a); free(s->b); free(s->terms); free(s);
}

/* Entropy-optimal 1-cache-line SoA TAGS probe:
 * - On MISS: touches ONLY the 32B tag block (never touches REFS, no Bloom needed!).
 * - On HIT:  reads REFS[b][slot] directly (u16 if REF16 else u32). */
static fidx_status probe_slot(const fidx_reader *r, uint32_t group, uint64_t hash, uint32_t *ref_out)
{
    const fx_group_view *gv = &r->col->groups[group];
    *ref_out = 0u;
    if (!gv->buckets) return FIDX_OK;

    const uint8_t *tags = r->file->base + gv->tag_off;
    const uint8_t *refs = r->file->base + gv->ref_off;
    bool is_ref16 = (gv->flags & FX_GFLAG_REF16) != 0u;
    uint32_t idx = fx_bucket_index(hash, gv->buckets);
    uint16_t fp = fx_fingerprint(hash);
    uint32_t found_ref = 0u;

    for (uint32_t step = 0; step < gv->buckets; ++step) {
        uint32_t b = (idx + step) & (gv->buckets - 1u);
        const uint8_t *tb = tags + (size_t)b * FX_TAG_BLOCK;
        unsigned mask = fx_tag_match_mask(tb, fp);
        if (mask) {
            /* Multiple matches in the same bucket or across buckets -> UNAVAILABLE. */
            if (found_ref || (mask & (mask - 1u))) return FIDX_UNAVAILABLE;
            unsigned slot = (unsigned)__builtin_ctz(mask) >> 1;
            if (is_ref16) {
                found_ref = FX_REF_INLINE | (uint32_t)fx_u16(refs + (size_t)b * FX_REF16_BLOCK + 2u * slot);
            } else {
                found_ref = fx_u32(refs + (size_t)b * FX_REF32_BLOCK + 4u * slot);
            }
        }
        /* Terminate inside the SAME 32B TAGS cache line if slot 15 is EMPTY (fp == 0)! */
        if (fx_u16(tb + 30u) == 0u) break;
    }
    *ref_out = found_ref;
    return FIDX_OK;
}

static fidx_status decode_all_postings(const uint8_t *posts, size_t post_len, uint32_t ref,
                                       uint32_t group_rows, uint32_t *dst, uint32_t cap,
                                       uint32_t *count_out)
{
    uint32_t total = 0;
    while (ref) {
        fx_frame_hdr hdr;
        uint32_t take = 0;
        if (total + FX_FRAME_ROWS > cap) {
            uint32_t fcnt = 0;
            if (!fx_read_frame_hdr(posts, post_len, ref, group_rows, &hdr, &fcnt)) return FIDX_CORRUPT;
            if (total + fcnt > cap) return FIDX_NOMEM;
        }
        if (!fx_decode_frame(posts, post_len, ref, group_rows, &hdr, dst + total, &take))
            return FIDX_CORRUPT;
        total += take;
        ref = hdr.next_ref;
    }
    *count_out = total;
    return FIDX_OK;
}

bool fidx_should_pushdown(uint32_t selected, uint32_t group_rows, uint32_t pages_in_group)
{
    if (!group_rows) return false;
    if (!selected) return true;
    /* Default 1/1000 rule (exact dual of 3/100 storage cutoff: 0.03^2 = 0.0009 < 0.001). */
    if (!pages_in_group) return (uint64_t)selected * 1000u <= (uint64_t)group_rows;
    /* Bernoulli page-hit expectation: push down iff expected page hit fraction <= 50%
     * (1 - (1 - K/N)^(N/M) <= 0.5  <=>  K/N <= ln(2) * M / N  <=>  K * 100 <= 69 * M). */
    return (uint64_t)selected * 100u <= (uint64_t)pages_in_group * 69u;
}

fidx_status fidx_lookup_into(const fidx_reader *r, uint32_t group, uint32_t group_rows,
                             fidx_predicate predicate, const void *key, size_t key_size,
                             fidx_scratch *s, uint32_t *out_rows, uint32_t out_cap,
                             uint32_t *out_count)
{
    if (!out_count) return FIDX_INVALID;
    *out_count = 0u;
    if (!r || !s || (!key && key_size) || (!out_rows && out_cap)) return FIDX_INVALID;
    if (group >= r->file->group_count || r->file->rows[group] != group_rows) return FIDX_MISMATCH;
    if (group_rows < FIDX_MIN_ROWS || !fx_supports(r->col->pipeline, predicate, key_size))
        return FIDX_UNAVAILABLE;

    uint64_t hash = fx_hash(key, key_size, r->col->pipeline, r->col->seed);
    uint32_t ref = 0;
    fidx_status st = probe_slot(r, group, hash, &ref);
    if (st != FIDX_OK || !ref) return st;
    if ((ref & FX_REF_OMIT_FLAG) && !(ref & FX_REF_INLINE)) {
        *out_count = ref & FX_REF_PAYLOAD;
        return FIDX_UNAVAILABLE;
    }

    if (ref & FX_REF_INLINE) {
        uint32_t row = ref & ~FX_REF_INLINE;
        if (row >= group_rows) return FIDX_CORRUPT;
        *out_count = 1u;
        if (out_cap < 1u) return FIDX_NOMEM;
        out_rows[0] = row;
        return FIDX_OK;
    }

    const fx_group_view *gv = &r->col->groups[group];
    uint32_t count = 0;
    st = decode_all_postings(r->file->base + gv->post_off, gv->post_bytes, ref, group_rows,
                             out_rows, out_cap, &count);
    if (st != FIDX_OK) return st;
    *out_count = count;
    return FIDX_OK;
}

static uint32_t gallop_find(const uint32_t *arr, uint32_t lo, uint32_t n, uint32_t target)
{
    if (lo >= n || arr[lo] >= target) return lo;
    uint32_t step = 1u;
    while (lo + step < n && arr[lo + step] < target) { lo += step; step <<= 1; }
    uint32_t hi = (lo + step < n) ? (lo + step + 1u) : n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (arr[mid] < target) lo = mid + 1u; else hi = mid;
    }
    return lo;
}

static fidx_status intersect_stream(uint32_t *cand, uint32_t cn,
                                    const uint8_t *posts, size_t post_len, uint32_t ref,
                                    uint32_t group_rows, uint32_t *out_n)
{
    uint32_t frame[FX_FRAME_ROWS];
    uint32_t ci = 0, wn = 0;
    while (ref && ci < cn) {
        fx_frame_hdr hdr;
        uint32_t fcnt = 0;
        if (!fx_read_frame_hdr(posts, post_len, ref, group_rows, &hdr, &fcnt)) return FIDX_CORRUPT;
        if (!hdr.is_short && hdr.last_row < cand[ci]) { ref = hdr.next_ref; continue; }
        if (!fx_decode_frame(posts, post_len, ref, group_rows, &hdr, frame, &fcnt)) return FIDX_CORRUPT;
        uint32_t fi = 0;
        while (ci < cn && fi < fcnt) {
            uint32_t x = cand[ci], y = frame[fi];
            if (x == y) { cand[wn++] = x; ++ci; ++fi; }
            else if (x < y) ci = gallop_find(cand, ci + 1u, cn, y);
            else fi = gallop_find(frame, fi + 1u, fcnt, x);
        }
        ref = hdr.next_ref;
    }
    *out_n = wn;
    return FIDX_OK;
}

static fidx_status eval_and_scratch(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                                    size_t term_count, fidx_scratch *s, uint32_t *out_count)
{
    *out_count = 0u;
    if (!s || (!terms && term_count)) return FIDX_INVALID;
    if (term_count > s->terms_cap) return FIDX_NOMEM;

    const uint8_t *source = NULL;
    size_t usable = 0;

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
        uint32_t ref = 0;
        fidx_status st = probe_slot(t->index, group, hash, &ref);
        if (st != FIDX_OK) continue;
        if (!ref) return FIDX_OK;
        if ((ref & FX_REF_OMIT_FLAG) && !(ref & FX_REF_INLINE)) continue;

        uint32_t cnt = 1u;
        const fx_group_view *gv = &t->index->col->groups[group];
        const uint8_t *posts = t->index->file->base + gv->post_off;
        if (!(ref & FX_REF_INLINE)) {
            fx_frame_hdr hdr;
            uint32_t fcnt = 0;
            if (!fx_read_frame_hdr(posts, gv->post_bytes, ref, group_rows, &hdr, &fcnt))
                return FIDX_CORRUPT;
            cnt = hdr.remaining;
        }
        s->terms[usable++] = (fx_and_term){
            .reader = t->index, .ref = ref, .count = cnt,
            .post_bytes = gv->post_bytes, .posts = posts
        };
    }

    if (!usable) return FIDX_UNAVAILABLE;

    for (size_t i = 1; i < usable; ++i) {
        fx_and_term key = s->terms[i];
        size_t j = i;
        while (j > 0 && s->terms[j - 1].count > key.count) { s->terms[j] = s->terms[j - 1]; --j; }
        s->terms[j] = key;
    }

    uint32_t cn = 0;
    if (s->terms[0].ref & FX_REF_INLINE) {
        if (s->cap < 1u) return FIDX_NOMEM;
        uint32_t row = s->terms[0].ref & ~FX_REF_INLINE;
        if (row >= group_rows) return FIDX_CORRUPT;
        s->a[0] = row; cn = 1u;
    } else {
        fidx_status st = decode_all_postings(s->terms[0].posts, s->terms[0].post_bytes,
                                             s->terms[0].ref, group_rows, s->a, s->cap, &cn);
        if (st != FIDX_OK) return st;
    }

    for (size_t i = 1; i < usable && cn > 0; ++i) {
        fx_and_term *tm = &s->terms[i];
        if (tm->ref & FX_REF_INLINE) {
            uint32_t row = tm->ref & ~FX_REF_INLINE;
            uint32_t pos = gallop_find(s->a, 0, cn, row);
            if (pos < cn && s->a[pos] == row) { s->a[0] = row; cn = 1u; }
            else cn = 0u;
        } else {
            fidx_status st = intersect_stream(s->a, cn, tm->posts, tm->post_bytes,
                                              tm->ref, group_rows, &cn);
            if (st != FIDX_OK) return st;
        }
    }

    *out_count = cn;
    /* Enforce <= 1/1000 selection pushdown cutoff: above 0.1%, sequential scan wins. */
    if (cn && !fidx_should_pushdown(cn, group_rows, 0u)) return FIDX_UNAVAILABLE;
    return FIDX_OK;
}

fidx_status fidx_and_into(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                          size_t term_count, fidx_scratch *s, uint32_t *out_rows,
                          uint32_t out_cap, uint32_t *out_count)
{
    if (!out_count || (!out_rows && out_cap)) return FIDX_INVALID;
    uint32_t cn = 0;
    fidx_status st = eval_and_scratch(group, group_rows, terms, term_count, s, &cn);
    *out_count = cn;
    if (st != FIDX_OK || !cn) return st;
    if (cn > out_cap) return FIDX_NOMEM;
    memcpy(out_rows, s->a, (size_t)cn * sizeof(*out_rows));
    return FIDX_OK;
}

fidx_status fidx_select_and(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                            size_t term_count, fidx_scratch *s,
                            fidx_row_emit_fn emit, void *ctx, uint32_t *out_count)
{
    if (!out_count) return FIDX_INVALID;
    uint32_t cn = 0;
    fidx_status st = eval_and_scratch(group, group_rows, terms, term_count, s, &cn);
    *out_count = cn;
    if (st != FIDX_OK || !cn || !emit) return st;
    for (uint32_t i = 0; i < cn; ++i) {
        if (!emit(ctx, s->a[i])) break;
    }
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
                              uint32_t first_group, uint32_t count, fidx_group_probe *out)
{
    if (!r || !key || key->reader != r || (count && !out)) return FIDX_INVALID;
    if (first_group > r->file->group_count || count > r->file->group_count - first_group)
        return FIDX_MISMATCH;

    bool supported = fx_supports(r->col->pipeline, key->predicate, key->size);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t g = first_group + i;
        uint32_t grows = r->file->rows[g];
        if (grows < FIDX_MIN_ROWS || !supported) { out[i] = (fidx_group_probe){FIDX_UNAVAILABLE, 0u}; continue; }
        uint32_t ref = 0;
        fidx_status st = probe_slot(r, g, key->hash, &ref);
        if (st != FIDX_OK) { out[i] = (fidx_group_probe){st, 0u}; continue; }
        if (!ref) { out[i] = (fidx_group_probe){FIDX_OK, 0u}; continue; }
        if ((ref & FX_REF_OMIT_FLAG) && !(ref & FX_REF_INLINE)) {
            out[i] = (fidx_group_probe){FIDX_UNAVAILABLE, ref & FX_REF_PAYLOAD};
            continue;
        }
        if (ref & FX_REF_INLINE) { out[i] = (fidx_group_probe){FIDX_OK, 1u}; continue; }
        const fx_group_view *gv = &r->col->groups[g];
        fx_frame_hdr hdr;
        uint32_t fcnt = 0;
        if (!fx_read_frame_hdr(r->file->base + gv->post_off, gv->post_bytes, ref, grows, &hdr, &fcnt))
            out[i] = (fidx_group_probe){FIDX_CORRUPT, 0u};
        else
            out[i] = (fidx_group_probe){FIDX_OK, hdr.remaining};
    }
    return FIDX_OK;
}
