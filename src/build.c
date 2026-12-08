#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint64_t hash;
    uint32_t row;
} fx_entry;

struct fidx_built_group {
    uint32_t group;
    fx_group_layout layout;
    fidx_group_stats stats;
    uint8_t *tags;
    uint8_t *refs;
    size_t refs_bytes;
    uint8_t *postings;
};

struct fidx_col_writer {
    char *column;
    char *pipe_text;
    fx_pipeline pipeline;
    uint64_t seed;
    uint32_t groups;
    uint32_t next;
    uint32_t seen;
    uint32_t *rows;
    fx_group_layout *layouts;
    fx_buf tags;
    fx_buf refs;
    fx_buf postings;
    fx_entry *entries;
    size_t entries_cap;
    uint32_t entry_count;
    fidx_group_stats stats;
    bool active;
    bool poisoned;
};

static int cmp_entries(const void *a, const void *b)
{
    const fx_entry *x = (const fx_entry *)a, *y = (const fx_entry *)b;
    if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
    return (x->row > y->row) - (x->row < y->row);
}

static bool sort_entries(fx_entry *a, uint32_t n)
{
    if (n <= 64u) {
        qsort(a, n, sizeof(*a), cmp_entries);
        return true;
    }
    fx_entry *tmp = malloc((size_t)n * sizeof(*tmp));
    if (!tmp) return false;

    uint32_t cnt[256] = {0};
    for (uint32_t i = 0; i < n; ++i) ++cnt[a[i].hash >> 56];
    uint32_t off[256], cur[256];
    uint32_t sum = 0;
    for (unsigned b = 0; b < 256u; ++b) { off[b] = sum; sum += cnt[b]; }
    memcpy(cur, off, sizeof(off));
    for (uint32_t i = 0; i < n; ++i) tmp[cur[a[i].hash >> 56]++] = a[i];

    for (unsigned b = 0; b < 256u; ++b) {
        uint32_t m = cnt[b];
        if (!m) continue;
        fx_entry *src = tmp + off[b], *dst = a + off[b];
        if (m <= 128u) {
            memcpy(dst, src, (size_t)m * sizeof(*dst));
            qsort(dst, m, sizeof(*dst), cmp_entries);
        } else {
            uint32_t c2[256] = {0};
            for (uint32_t i = 0; i < m; ++i) ++c2[(src[i].hash >> 48) & 255u];
            uint32_t o2[256], cur2[256];
            uint32_t s2 = 0;
            for (unsigned k = 0; k < 256u; ++k) { o2[k] = s2; s2 += c2[k]; }
            memcpy(cur2, o2, sizeof(o2));
            for (uint32_t i = 0; i < m; ++i) dst[cur2[(src[i].hash >> 48) & 255u]++] = src[i];
            for (unsigned k = 0; k < 256u; ++k)
                if (c2[k] > 1u) qsort(dst + o2[k], c2[k], sizeof(*dst), cmp_entries);
        }
    }
    free(tmp);
    return true;
}

static bool soa_insert32(uint8_t *tags, uint8_t *refs, uint32_t bcnt, uint64_t hash, uint32_t ref)
{
    uint32_t idx = fx_bucket_index(hash, bcnt);
    uint16_t fp = fx_fingerprint(hash);
    for (uint32_t step = 0; step < bcnt; ++step) {
        uint32_t b = (idx + step) & (bcnt - 1u);
        uint8_t *tb = tags + (size_t)b * FX_TAG_BLOCK;
        uint8_t *rb = refs + (size_t)b * FX_REF32_BLOCK;
        for (unsigned s = 0; s < FX_BUCKET_SLOTS; ++s) {
            if (fx_u16(tb + 2u * s) == 0u) {
                fx_put16(tb + 2u * s, fp);
                fx_put32(rb + 4u * s, ref);
                return true;
            }
        }
    }
    return false;
}

static bool soa_insert16(uint8_t *tags, uint8_t *refs, uint32_t bcnt, uint64_t hash, uint16_t row)
{
    uint32_t idx = fx_bucket_index(hash, bcnt);
    uint16_t fp = fx_fingerprint(hash);
    for (uint32_t step = 0; step < bcnt; ++step) {
        uint32_t b = (idx + step) & (bcnt - 1u);
        uint8_t *tb = tags + (size_t)b * FX_TAG_BLOCK;
        uint8_t *rb = refs + (size_t)b * FX_REF16_BLOCK;
        for (unsigned s = 0; s < FX_BUCKET_SLOTS; ++s) {
            if (fx_u16(tb + 2u * s) == 0u) {
                fx_put16(tb + 2u * s, fp);
                fx_put16(rb + 2u * s, row);
                return true;
            }
        }
    }
    return false;
}

static fidx_status encode_sorted_entries(fx_entry *entries, uint32_t count, uint32_t group_rows,
                                         fx_group_layout *layout, fidx_group_stats *stats,
                                         uint8_t **out_tags, uint8_t **out_refs,
                                         size_t *out_refs_bytes, fx_buf *out_postings)
{
    *layout = (fx_group_layout){0};
    *stats = (fidx_group_stats){0};
    *out_tags = NULL;
    *out_refs = NULL;
    *out_refs_bytes = 0;
    if (!count) return FIDX_OK;

    if (!sort_entries(entries, count)) return FIDX_NOMEM;

    uint32_t distinct = 1u;
    bool all_unique = true;
    for (uint32_t i = 1; i < count; ++i) {
        if (entries[i].hash != entries[i - 1u].hash) ++distinct;
        else all_unique = false;
    }

    uint32_t bcnt = fx_bucket_count_for(distinct);
    bool use_ref16 = all_unique && group_rows <= 65536u;
    size_t ref_block = use_ref16 ? FX_REF16_BLOCK : FX_REF32_BLOCK;
    uint8_t *tags = calloc((size_t)bcnt, FX_TAG_BLOCK);
    uint8_t *refs = calloc((size_t)bcnt, ref_block);
    uint32_t *row_buf = use_ref16 ? NULL : malloc((size_t)count * sizeof(*row_buf));
    if (!tags || !refs || (!use_ref16 && !row_buf)) {
        free(tags); free(refs); free(row_buf);
        return FIDX_NOMEM;
    }

    fidx_status st = FIDX_OK;
    if (use_ref16) {
        stats->occupied_slots = count;
        stats->inline_slots = count;
        stats->largest_slot = 1u;
        for (uint32_t i = 0; i < count; ++i) {
            if (!soa_insert16(tags, refs, bcnt, entries[i].hash, (uint16_t)entries[i].row)) {
                st = FIDX_CORRUPT;
                break;
            }
        }
    } else {
        for (uint32_t i = 0; i < count;) {
            uint64_t h = entries[i].hash;
            uint32_t j = i + 1u;
            while (j < count && entries[j].hash == h) ++j;
            uint32_t k = j - i;
            ++stats->occupied_slots;
            if (k > stats->largest_slot) stats->largest_slot = k;

            uint32_t ref = 0;
            if (fx_omit(k, group_rows)) {
                ++stats->omitted_slots;
                stats->omitted_rows += k;
                /* Save exact row_count only (zero row IDs stored!). */
                ref = FX_REF_OMIT_FLAG | (k & FX_REF_PAYLOAD);
            } else if (k == 1u) {
                ++stats->inline_slots;
                ref = FX_REF_INLINE | entries[i].row;
            } else {
                for (uint32_t r = 0; r < k; ++r) row_buf[r] = entries[i + r].row;
                if (!fx_encode_postings(out_postings, row_buf, k, &ref)) {
                    st = FIDX_NOMEM;
                    break;
                }
            }
            if (!soa_insert32(tags, refs, bcnt, h, ref)) {
                st = FIDX_CORRUPT;
                break;
            }
            i = j;
        }
    }

    free(row_buf);
    if (st != FIDX_OK) { free(tags); free(refs); return st; }

    layout->buckets = bcnt;
    layout->flags = use_ref16 ? FX_GFLAG_REF16 : 0u;
    layout->posting_bytes = (uint32_t)out_postings->n;
    *out_tags = tags;
    *out_refs = refs;
    *out_refs_bytes = (size_t)bcnt * ref_block;
    return FIDX_OK;
}

static bool ingest_batch_into(fx_entry *dst, uint32_t *dst_n, uint32_t *seen,
                              uint32_t max_rows, fx_pipeline pipe, uint64_t seed,
                              const fidx_binary_batch *b)
{
    if (!b || !b->offsets || (b->offset_width != 4u && b->offset_width != 8u) ||
        (!b->data && b->data_size) || b->count > max_rows - *seen) return false;
    uint64_t end = (uint64_t)b->start + b->count;
    if (end + 1u > b->offsets_size / b->offset_width) return false;
    if (b->validity ? (end + 7u) / 8u > b->validity_size : b->validity_size != 0u) return false;

    const uint8_t *bytes = b->data ? (const uint8_t *)b->data : (const uint8_t *)"";
    uint32_t n = *dst_n, row = *seen;

    if (b->offset_width == 4u) {
        const int32_t *offs = (const int32_t *)b->offsets;
        int32_t prev = offs[b->start];
        if (prev < 0 || (uint64_t)prev > b->data_size) return false;
        if (!b->validity) {
            for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
                int32_t next = offs[i + 1u];
                if (next < prev || (uint64_t)next > b->data_size) return false;
                dst[n++] = (fx_entry){fx_hash(bytes + (size_t)prev, (size_t)(next - prev), pipe, seed), row};
                prev = next;
            }
        } else {
            for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
                int32_t next = offs[i + 1u];
                if (next < prev || (uint64_t)next > b->data_size) return false;
                if (b->validity[i >> 3] & (1u << (i & 7u)))
                    dst[n++] = (fx_entry){fx_hash(bytes + (size_t)prev, (size_t)(next - prev), pipe, seed), row};
                prev = next;
            }
        }
    } else {
        const int64_t *offs = (const int64_t *)b->offsets;
        int64_t prev = offs[b->start];
        if (prev < 0 || (uint64_t)prev > b->data_size) return false;
        for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
            int64_t next = offs[i + 1u];
            if (next < prev || (uint64_t)next > b->data_size) return false;
            if (!b->validity || (b->validity[i >> 3] & (1u << (i & 7u))))
                dst[n++] = (fx_entry){fx_hash(bytes + (size_t)prev, (size_t)(next - prev), pipe, seed), row};
            prev = next;
        }
    }
    *dst_n = n;
    *seen = row;
    return true;
}

fidx_status fidx_col_writer_open(fidx_col_writer **out, const char *column,
                                 const char *pipeline, uint64_t seed,
                                 uint32_t group_count, const uint32_t *group_rows)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!column || !*column || !pipeline || group_count > FIDX_MAX_GROUPS ||
        (group_count && !group_rows)) return FIDX_INVALID;
    size_t clen = strlen(column), plen = strlen(pipeline);
    fx_pipeline pipe;
    if (clen > FX_COLUMN_MAX || plen > FX_PIPE_MAX || !fx_parse_pipeline(pipeline, &pipe))
        return FIDX_INVALID;
    for (uint32_t g = 0; g < group_count; ++g)
        if (group_rows[g] > FIDX_MAX_ROWS) return FIDX_INVALID;

    fidx_col_writer *w = calloc(1, sizeof(*w));
    if (!w) return FIDX_NOMEM;
    w->column = strdup(column);
    w->pipe_text = strdup(pipeline);
    w->rows = group_count ? malloc((size_t)group_count * sizeof(*w->rows)) : NULL;
    w->layouts = group_count ? calloc(group_count, sizeof(*w->layouts)) : NULL;
    if (!w->column || !w->pipe_text || (group_count && (!w->rows || !w->layouts))) {
        fidx_col_writer_close(w);
        return FIDX_NOMEM;
    }
    if (group_count) memcpy(w->rows, group_rows, (size_t)group_count * sizeof(*w->rows));
    w->pipeline = pipe;
    w->seed = seed;
    w->groups = group_count;
    *out = w;
    return FIDX_OK;
}

void fidx_col_writer_close(fidx_col_writer *w)
{
    if (!w) return;
    free(w->column);
    free(w->pipe_text);
    free(w->rows);
    free(w->layouts);
    free(w->tags.p);
    free(w->refs.p);
    free(w->postings.p);
    free(w->entries);
    free(w);
}

fidx_status fidx_col_writer_skip(fidx_col_writer *w)
{
    if (!w || w->poisoned || w->active || w->next == w->groups || w->rows[w->next] >= FIDX_MIN_ROWS)
        return FIDX_INVALID;
    w->layouts[w->next++] = (fx_group_layout){0};
    w->stats = (fidx_group_stats){0};
    return FIDX_OK;
}

fidx_status fidx_col_writer_begin(fidx_col_writer *w)
{
    if (!w || w->poisoned || w->active || w->next == w->groups || w->rows[w->next] < FIDX_MIN_ROWS)
        return FIDX_INVALID;
    uint32_t rows = w->rows[w->next];
    if (w->entries_cap < rows) {
        fx_entry *e = realloc(w->entries, (size_t)rows * sizeof(*e));
        if (!e) { w->poisoned = true; return FIDX_NOMEM; }
        w->entries = e;
        w->entries_cap = rows;
    }
    w->entry_count = 0;
    w->seen = 0;
    w->active = true;
    return FIDX_OK;
}

fidx_status fidx_col_writer_add(fidx_col_writer *w, const void *key, size_t key_size)
{
    if (!w || w->poisoned || !w->active || w->seen == w->rows[w->next] || (!key && key_size))
        return FIDX_INVALID;
    if (key) {
        w->entries[w->entry_count++] =
            (fx_entry){fx_hash(key, key_size, w->pipeline, w->seed), w->seen};
    }
    ++w->seen;
    return FIDX_OK;
}

fidx_status fidx_col_writer_batch(fidx_col_writer *w, const fidx_binary_batch *batch)
{
    if (!w || w->poisoned || !w->active) return FIDX_INVALID;
    if (!ingest_batch_into(w->entries, &w->entry_count, &w->seen, w->rows[w->next],
                           w->pipeline, w->seed, batch)) {
        w->poisoned = true;
        return FIDX_INVALID;
    }
    return FIDX_OK;
}

fidx_status fidx_col_writer_end(fidx_col_writer *w)
{
    if (!w || w->poisoned || !w->active || w->seen != w->rows[w->next]) return FIDX_INVALID;
    w->active = false;
    uint8_t *tags = NULL, *refs = NULL;
    size_t refs_bytes = 0;
    fx_buf posts = {0};
    fx_group_layout layout;
    fidx_status st = encode_sorted_entries(w->entries, w->entry_count, w->rows[w->next],
                                           &layout, &w->stats, &tags, &refs, &refs_bytes, &posts);
    if (st == FIDX_OK) {
        if (!fx_buf_append(&w->tags, tags, (size_t)layout.buckets * FX_TAG_BLOCK) ||
            !fx_buf_append(&w->refs, refs, refs_bytes) ||
            !fx_buf_append(&w->postings, posts.p, posts.n)) {
            st = FIDX_NOMEM;
        }
    }
    free(tags); free(refs); free(posts.p);
    if (st != FIDX_OK) { w->poisoned = true; return st; }
    w->layouts[w->next++] = layout;
    return FIDX_OK;
}

fidx_status fidx_build_group(const fidx_col_writer *w, uint32_t group,
                             const fidx_binary_batch *batches, size_t batch_count,
                             fidx_built_group **out)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!w || group >= w->groups || w->rows[group] < FIDX_MIN_ROWS || (!batches && batch_count))
        return FIDX_INVALID;
    uint32_t rows = w->rows[group];
    fx_entry *entries = malloc((size_t)rows * sizeof(*entries));
    if (!entries) return FIDX_NOMEM;
    uint32_t n = 0, seen = 0;
    for (size_t i = 0; i < batch_count; ++i) {
        if (!ingest_batch_into(entries, &n, &seen, rows, w->pipeline, w->seed, &batches[i])) {
            free(entries);
            return FIDX_INVALID;
        }
    }
    if (seen != rows) { free(entries); return FIDX_INVALID; }

    fidx_built_group *bg = calloc(1, sizeof(*bg));
    if (!bg) { free(entries); return FIDX_NOMEM; }
    bg->group = group;
    fx_buf posts = {0};
    fidx_status st = encode_sorted_entries(entries, n, rows, &bg->layout, &bg->stats,
                                           &bg->tags, &bg->refs, &bg->refs_bytes, &posts);
    free(entries);
    if (st != FIDX_OK) { free(posts.p); fidx_built_group_free(bg); return st; }
    bg->postings = posts.p;
    *out = bg;
    return FIDX_OK;
}

fidx_status fidx_col_writer_append_group(fidx_col_writer *w, const fidx_built_group *g)
{
    if (!w || w->poisoned || w->active || !g || g->group != w->next) return FIDX_INVALID;
    if (!fx_buf_append(&w->tags, g->tags, (size_t)g->layout.buckets * FX_TAG_BLOCK) ||
        !fx_buf_append(&w->refs, g->refs, g->refs_bytes) ||
        !fx_buf_append(&w->postings, g->postings, g->layout.posting_bytes)) {
        w->poisoned = true;
        return FIDX_NOMEM;
    }
    w->layouts[w->next++] = g->layout;
    w->stats = g->stats;
    return FIDX_OK;
}

void fidx_built_group_free(fidx_built_group *g)
{
    if (!g) return;
    free(g->tags); free(g->refs); free(g->postings);
    free(g);
}

fidx_group_stats fidx_col_writer_group_stats(const fidx_col_writer *w)
{
    return w ? w->stats : (fidx_group_stats){0};
}

static int cmp_cols(const void *a, const void *b)
{
    const fidx_col_writer *x = *(const fidx_col_writer *const *)a;
    const fidx_col_writer *y = *(const fidx_col_writer *const *)b;
    return strcmp(x->column, y->column);
}

static bool write_all(int fd, const uint8_t *p, size_t n, uint32_t *crc)
{
    *crc = fx_crc32c(*crc, p, n);
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        p += (size_t)w; n -= (size_t)w;
    }
    return true;
}

static bool sync_fd(int fd)
{
    int r;
    do r = fsync(fd); while (r < 0 && errno == EINTR);
    return r == 0;
}

static int open_parent_dir(const char *path, const char **base_out)
{
    const char *slash = strrchr(path, '/');
    *base_out = slash ? slash + 1 : path;
    if (!slash) return open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (slash == path) return open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char *dir = strndup(path, (size_t)(slash - path));
    if (!dir) return -1;
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(dir);
    return fd;
}

fidx_status fidx_publish(const char *path, const uint8_t source[FIDX_SOURCE_BYTES],
                         fidx_col_writer *const *columns, size_t column_count,
                         const void *page_map, size_t page_map_size)
{
    if (!path || !*path || !source || !columns || !column_count ||
        column_count > FIDX_MAX_COLUMNS || (!page_map && page_map_size))
        return FIDX_INVALID;

    fidx_col_writer **sorted = malloc(column_count * sizeof(*sorted));
    if (!sorted) return FIDX_NOMEM;
    for (size_t i = 0; i < column_count; ++i) {
        fidx_col_writer *w = columns[i];
        if (!w || w->poisoned || w->active || w->next != w->groups) { free(sorted); return FIDX_INVALID; }
        sorted[i] = w;
    }
    qsort(sorted, column_count, sizeof(*sorted), cmp_cols);

    uint32_t groups = sorted[0]->groups;
    const uint32_t *rows = sorted[0]->rows;
    for (size_t i = 1; i < column_count; ++i) {
        if (strcmp(sorted[i - 1]->column, sorted[i]->column) == 0 ||
            sorted[i]->groups != groups ||
            (groups && memcmp(sorted[i]->rows, rows, (size_t)groups * sizeof(*rows)) != 0)) {
            free(sorted);
            return FIDX_INVALID;
        }
    }

    fx_buf col_sec = {0};
    uint64_t t_total = 0, r_total = 0, p_total = 0;
    for (size_t i = 0; i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        size_t nlen = strlen(w->column), plen = strlen(w->pipe_text);
        uint8_t pref[FX_COL_PREFIX];
        fx_put64(pref + 0, w->seed);
        fx_put16(pref + 8, (uint16_t)nlen);
        fx_put16(pref + 10, (uint16_t)plen);
        fx_put32(pref + 12, 0u);
        fx_put64(pref + 16, 0u);
        if (!fx_buf_append(&col_sec, pref, sizeof(pref)) ||
            !fx_buf_append(&col_sec, w->column, nlen) ||
            !fx_buf_append(&col_sec, w->pipe_text, plen)) {
            free(col_sec.p); free(sorted); return FIDX_NOMEM;
        }
        for (uint32_t g = 0; g < groups; ++g) {
            uint8_t gd[FX_GROUP_DESC];
            fx_put32(gd + 0, w->layouts[g].buckets);
            fx_put32(gd + 4, w->layouts[g].flags);
            fx_put32(gd + 8, w->layouts[g].posting_bytes);
            if (!fx_buf_append(&col_sec, gd, sizeof(gd))) {
                free(col_sec.p); free(sorted); return FIDX_NOMEM;
            }
        }
        t_total += w->tags.n;
        r_total += w->refs.n;
        p_total += w->postings.n;
    }

    fidx_section_info secs[6];
    uint32_t sc = 0;
    uint64_t rows_bytes = (uint64_t)groups * 4u;
    secs[sc++] = (fidx_section_info){FIDX_SEC_ROWS,     0, 0, rows_bytes};
    secs[sc++] = (fidx_section_info){FIDX_SEC_COLUMNS,  0, 0, col_sec.n};
    secs[sc++] = (fidx_section_info){FIDX_SEC_TAGS,     0, 0, t_total};
    secs[sc++] = (fidx_section_info){FIDX_SEC_REFS,     0, 0, r_total};
    secs[sc++] = (fidx_section_info){FIDX_SEC_POSTINGS, 0, 0, p_total};
    if (page_map_size) secs[sc++] = (fidx_section_info){FIDX_SEC_PAGE_MAP, 0, 0, page_map_size};

    uint64_t off = FX_HEADER_BYTES + (uint64_t)sc * FX_SEC_ENTRY;
    for (uint32_t i = 0; i < sc; ++i) { secs[i].offset = off; off += secs[i].size; }
    uint64_t body_size = off;

    uint8_t hdr[FX_HEADER_BYTES] = {0};
    memcpy(hdr, FIDX_MAGIC, 4);
    fx_put32(hdr + 4, FIDX_VERSION);
    fx_put32(hdr + 8, 0u);
    fx_put32(hdr + 12, sc);
    memcpy(hdr + 16, source, FIDX_SOURCE_BYTES);
    fx_put64(hdr + 48, body_size);
    fx_put32(hdr + 56, groups);
    fx_put32(hdr + 60, (uint32_t)column_count);

    uint8_t sec_raw[6 * FX_SEC_ENTRY];
    for (uint32_t i = 0; i < sc; ++i) {
        uint8_t *e = sec_raw + (size_t)i * FX_SEC_ENTRY;
        fx_put32(e + 0, secs[i].type);
        fx_put32(e + 4, secs[i].flags);
        fx_put64(e + 8, secs[i].offset);
        fx_put64(e + 16, secs[i].size);
    }

    const char *base = NULL;
    int parent = open_parent_dir(path, &base);
    if (parent < 0 || !*base || !strcmp(base, ".") || !strcmp(base, "..")) {
        if (parent >= 0) close(parent);
        free(col_sec.p); free(sorted);
        return FIDX_IO;
    }

    char tmp[64];
    int fd = -1;
    uint64_t nonce = fx_xxh3(path, strlen(path), (uint64_t)getpid() ^ body_size);
    for (unsigned attempt = 0; attempt < 16u; ++attempt) {
        uint64_t h = fx_xxh3(&nonce, sizeof(nonce), attempt);
        static const char hex[] = "0123456789abcdef";
        memcpy(tmp, ".fidx.tmp.", 10);
        for (unsigned k = 0; k < 16u; ++k) tmp[10 + k] = hex[(h >> (4u * k)) & 15u];
        tmp[26] = '\0';
        fd = openat(parent, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST) break;
    }
    if (fd < 0) { close(parent); free(col_sec.p); free(sorted); return FIDX_IO; }

    uint32_t crc = 0;
    bool ok = write_all(fd, hdr, sizeof(hdr), &crc) &&
              write_all(fd, sec_raw, (size_t)sc * FX_SEC_ENTRY, &crc);
    if (ok && rows_bytes) ok = write_all(fd, (const uint8_t *)rows, (size_t)rows_bytes, &crc);
    if (ok && col_sec.n) ok = write_all(fd, col_sec.p, col_sec.n, &crc);
    for (size_t i = 0; ok && i < column_count; ++i)
        if (sorted[i]->tags.n) ok = write_all(fd, sorted[i]->tags.p, sorted[i]->tags.n, &crc);
    for (size_t i = 0; ok && i < column_count; ++i)
        if (sorted[i]->refs.n) ok = write_all(fd, sorted[i]->refs.p, sorted[i]->refs.n, &crc);
    for (size_t i = 0; ok && i < column_count; ++i)
        if (sorted[i]->postings.n) ok = write_all(fd, sorted[i]->postings.p, sorted[i]->postings.n, &crc);
    if (ok && page_map_size) ok = write_all(fd, (const uint8_t *)page_map, page_map_size, &crc);

    uint8_t trailer[FX_CRC_BYTES];
    fx_put32(trailer, crc);
    uint32_t dummy = 0;
    if (ok) ok = write_all(fd, trailer, sizeof(trailer), &dummy) && sync_fd(fd);
    close(fd);
    if (ok) ok = (renameat(parent, tmp, parent, base) == 0) && sync_fd(parent);
    if (!ok) unlinkat(parent, tmp, 0);
    close(parent);
    free(col_sec.p);
    free(sorted);
    return ok ? FIDX_OK : FIDX_IO;
}
