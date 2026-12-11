#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint64_t hash;
    uint32_t val; /* row during ingest, then bucket b before sort */
} fx_entry;

typedef struct {
    uint64_t hash;
    uint64_t mask;
    uint8_t used;
} fx_l1_slot;

struct fidx_built_group {
    uint32_t group;
    fx_group_layout layout;
    fidx_group_stats stats;
    uint64_t *ribbon1;
    uint64_t *ribbon2;
    fx_kv16 *bump;
    uint32_t bump_n;
};

struct fidx_col_writer {
    char *column;
    char *pipe_text;
    fx_pipeline pipeline;
    uint64_t seed;
    uint32_t groups;
    uint32_t next;
    uint32_t seen;
    uint32_t *page_ends;
    uint32_t page_count;
    uint32_t page_cap;
    uint32_t *rows;
    fx_group_layout *layouts;
    fx_buf fuse1;
    fx_buf fuse2;
    fx_buf buckets;
    fx_buf bumps;
    /* Cardinality-gated Global Ribbon candidate buffer (only populated when blk_bits==0 & groups<=54). */
    bool global_elig;
    fx_entry *g_entries;
    uint32_t g_count;
    size_t g_cap;
    uint64_t *global_ribbon;
    fx_ribbon_desc global_desc;
    fx_entry *entries;
    size_t entries_cap;
    fx_entry *sort_tmp;
    size_t sort_tmp_cap;
    fx_kv16 *kv1_buf;
    size_t kv1_cap;
    fx_kv64 *kv2_buf;
    uint32_t kv2_cap;
    fx_l1_slot *l1_buf;
    fx_ribbon_scratch scratch;
    uint32_t entry_count;
    bool prev_high_card;
    fidx_group_stats stats;
    bool active;
    bool poisoned;
};

static int cmp_entries(const void *a, const void *b)
{
    uint64_t x = ((const fx_entry *)a)->hash, y = ((const fx_entry *)b)->hash;
    return (x > y) - (x < y);
}

static inline void sort_small(fx_entry *a, uint32_t n)
{
    if (n <= 32u) {
        for (uint32_t i = 1u; i < n; ++i) {
            fx_entry key = a[i];
            uint32_t j = i;
            while (j > 0u && a[j - 1u].hash > key.hash) {
                a[j] = a[j - 1u];
                --j;
            }
            a[j] = key;
        }
    } else {
        qsort(a, n, sizeof(*a), cmp_entries);
    }
}

static bool sort_entries(fx_entry *a, uint32_t n, fx_entry **tmp_io, size_t *tmp_cap)
{
    if (n <= 64u) {
        sort_small(a, n);
        return true;
    }
    fx_entry *tmp = NULL;
    bool own_tmp = (!tmp_io || !tmp_cap);
    if (own_tmp) {
        tmp = (fx_entry *)fx_buddy_alloc((size_t)n * sizeof(*tmp));
        if (!tmp) return false;
    } else {
        if (*tmp_cap < n) {
            fx_entry *nt = (fx_entry *)fx_buddy_realloc(*tmp_io, 0u, (size_t)n * sizeof(*nt));
            if (!nt) return false;
            *tmp_io = nt;
            *tmp_cap = n;
        }
        tmp = *tmp_io;
    }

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
        if (m <= 64u) {
            memcpy(dst, src, (size_t)m * sizeof(*dst));
            sort_small(dst, m);
        } else {
            uint32_t c2[256] = {0};
            for (uint32_t i = 0; i < m; ++i) ++c2[(src[i].hash >> 48) & 255u];
            uint32_t o2[256], cur2[256];
            uint32_t s2 = 0;
            for (unsigned k = 0; k < 256u; ++k) { o2[k] = s2; s2 += c2[k]; }
            memcpy(cur2, o2, sizeof(o2));
            for (uint32_t i = 0; i < m; ++i) dst[cur2[(src[i].hash >> 48) & 255u]++] = src[i];
            for (unsigned k = 0; k < 256u; ++k)
                if (c2[k] > 1u) sort_small(dst + o2[k], c2[k]);
        }
    }
    if (own_tmp) fx_buddy_free(tmp);
    return true;
}

static uint8_t choose_blk_bits(uint32_t page_hint)
{
    if (page_hint == 0u) return 6u; /* Default: full 63-block precision */
    if (page_hint <= 2u) return 0u; /* 1-2 pages: pure 9-bit RG membership filter (0B RIBBON2!) */
    if (page_hint <= 7u) return 3u; /* 7 buckets, 12-bit R1, 8-bit R2 */
    if (page_hint <= 15u) return 4u; /* 15 buckets, 12-bit R1, 16-bit R2 */
    if (page_hint <= 31u) return 5u; /* 31 buckets, 14-bit R1, 32-bit R2 */
    return 6u; /* 63 buckets, 15-bit R1, 64-bit R2 */
}

static void emit_key(uint64_t h, uint64_t mask, uint8_t blk_bits, uint32_t fp_bits,
                     uint32_t B, uint32_t esc_tag, uint32_t tag_mask,
                     uint32_t hot_cut, fx_kv16 *kv1, uint32_t *distinct,
                     fx_kv64 **kv2, uint32_t *multi, uint32_t *kv2_cap,
                     fidx_group_stats *stats, bool *oom)
{
    if (blk_bits == 0u) {
        kv1[(*distinct)++] = (fx_kv16){h, fx_fp(h, fp_bits)};
        ++stats->single_block_keys;
        return;
    }
    uint32_t tag;
    int pop = __builtin_popcountll(mask);
    if (pop == 1) {
        tag = (uint32_t)__builtin_ctzll(mask);
        ++stats->single_block_keys;
    } else {
        /* Route BOTH multi-bucket AND hot keys through RIBBON2 so a RIBBON1 FP can
         * NEVER trigger a full-RG scan! Hot keys store all B bits set in RIBBON2. */
        tag = esc_tag;
        uint64_t r2_mask = mask;
        if ((uint32_t)pop > hot_cut) {
            r2_mask = (UINT64_C(1) << B) - UINT64_C(1);
            ++stats->hot_omitted_keys;
        } else {
            ++stats->multi_block_keys;
        }
        if (*multi == *kv2_cap) {
            uint32_t ncap = *kv2_cap ? *kv2_cap * 2u : 1024u;
            fx_kv64 *nk = (fx_kv64 *)fx_buddy_realloc(*kv2, (size_t)(*multi) * sizeof(*nk), (size_t)ncap * sizeof(*nk));
            if (!nk) { *oom = true; return; }
            *kv2 = nk; *kv2_cap = ncap;
        }
        (*kv2)[(*multi)++] = (fx_kv64){h, (fx_fp1(h) << B) | r2_mask};
    }
    kv1[(*distinct)++] = (fx_kv16){h, (uint16_t)(((uint32_t)fx_fp(h, fp_bits) << blk_bits) | (tag & tag_mask))};
}

static fidx_status encode_group_entries(fx_entry *entries, uint32_t count, uint32_t group_rows,
                                        const uint32_t *page_ends, uint32_t page_count,
                                        fidx_col_writer *ws,
                                        fx_group_layout *layout, fidx_group_stats *stats,
                                        uint64_t **out_r1, uint64_t **out_r2,
                                        fx_kv16 **out_bump, uint32_t *out_bump_n,
                                        uint32_t bucket_ends[FIDX_BLOCKS])
{
    *layout = (fx_group_layout){0};
    *stats = (fidx_group_stats){0};
    *out_r1 = NULL;
    *out_r2 = NULL;
    *out_bump = NULL;
    *out_bump_n = 0u;
    if (!count) return FIDX_OK;

    uint8_t blk_bits = choose_blk_bits(page_count);
    uint32_t B = fx_num_buckets(blk_bits);
    bool exact_pages = (blk_bits > 0u && page_count > 0u);

    /* Pass 1: map monotonic row -> exact bucket b in O(N) with zero binary search. */
    if (blk_bits > 0u) {
        if (exact_pages) {
            if (page_count <= B) {
                for (uint32_t p = 0; p < page_count; ++p) bucket_ends[p] = page_ends[p];
                for (uint32_t p = page_count; p < B; ++p) bucket_ends[p] = group_rows;
            } else {
                for (uint32_t b = 0; b < B; ++b) {
                    uint32_t lp = (b + 1u == B) ? (page_count - 1u)
                                                : (((b + 1u) * page_count) / B - 1u);
                    bucket_ends[b] = page_ends[lp];
                }
            }
            uint32_t b = 0;
            for (uint32_t i = 0; i < count; ++i) {
                while (b + 1u < B && entries[i].val >= bucket_ends[b]) ++b;
                entries[i].val = b;
            }
        } else {
            uint32_t b = 0;
            uint32_t nbr = (uint32_t)(((uint64_t)group_rows + B - 1u) / B);
            for (uint32_t i = 0; i < count; ++i) {
                while (b + 1u < B && entries[i].val >= nbr) {
                    ++b;
                    nbr = (uint32_t)(((uint64_t)(b + 1u) * group_rows + B - 1u) / B);
                    if (nbr > group_rows) nbr = group_rows;
                }
                entries[i].val = b;
            }
        }
    }

    uint32_t fp_bits = fx_fp_bits(blk_bits);
    uint32_t esc_tag = B;
    uint32_t tag_mask = blk_bits ? ((1u << blk_bits) - 1u) : 0u;
    uint32_t hot_cut = B / 2u;

    fx_kv16 *kv1 = ws ? ws->kv1_buf : NULL;
    fx_kv64 *kv2 = ws ? ws->kv2_buf : NULL;
    uint32_t kv2_cap = ws ? ws->kv2_cap : 0u;
    uint32_t distinct = 0, multi = 0;
    bool oom = false;

    /* Pass 2a: L1-resident low-cardinality dedup fast-path (skips radix sort for <=2048 distinct!).
     * Skip the probe attempt if previous RG in this column was already high-cardinality. */
    bool l1_ok = !(ws && ws->prev_high_card);
    fx_l1_slot *l1 = NULL;
    bool own_l1 = false;
    uint32_t l1_used = 0;
    if (l1_ok) {
        if (ws) {
            if (!ws->l1_buf) {
                ws->l1_buf = (fx_l1_slot *)fx_buddy_alloc(4096u * sizeof(*l1));
                if (!ws->l1_buf) return FIDX_NOMEM;
            }
            l1 = ws->l1_buf;
        } else {
            l1 = (fx_l1_slot *)fx_buddy_alloc(4096u * sizeof(*l1));
            if (!l1) return FIDX_NOMEM;
            own_l1 = true;
        }
        memset(l1, 0, 4096u * sizeof(*l1));
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t h = entries[i].hash;
            uint64_t m = blk_bits ? (UINT64_C(1) << entries[i].val) : 0u;
            uint32_t slot = (uint32_t)(h & 4095u);
            bool placed = false;
            for (uint32_t probe = 0; probe < 16u; ++probe) {
                uint32_t idx = (slot + probe) & 4095u;
                if (!l1[idx].used) {
                    if (l1_used >= 2048u) break;
                    l1[idx].used = 1u;
                    l1[idx].hash = h;
                    l1[idx].mask = m;
                    ++l1_used;
                    placed = true;
                    break;
                }
                if (l1[idx].hash == h) {
                    l1[idx].mask |= m;
                    placed = true;
                    break;
                }
            }
            if (!placed) { l1_ok = false; break; }
        }
    }

    /* Phase-scoped Buddy reuse: sort FIRST and release sort_tmp BEFORE allocating kv1,
     * so kv1 immediately reuses sort_tmp's exact hot buddy block (-16 MiB peak)! */
    if (!l1_ok) {
        if (own_l1) fx_buddy_free(l1);
        else if (ws && ws->l1_buf) { fx_buddy_free(ws->l1_buf); ws->l1_buf = NULL; }
        l1 = NULL;
        if (!sort_entries(entries, count, ws ? &ws->sort_tmp : NULL, ws ? &ws->sort_tmp_cap : NULL))
            return FIDX_NOMEM;
        if (ws && ws->sort_tmp) {
            fx_buddy_free(ws->sort_tmp);
            ws->sort_tmp = NULL;
            ws->sort_tmp_cap = 0u;
        }
    }

    size_t need_kv1 = l1_ok ? (size_t)(l1_used ? l1_used : 1u) : (size_t)count;
    if (ws) {
        if (ws->kv1_cap < need_kv1) {
            fx_kv16 *nk = (fx_kv16 *)fx_buddy_realloc(ws->kv1_buf, 0u, need_kv1 * sizeof(*nk));
            if (!nk) { if (own_l1) fx_buddy_free(l1); return FIDX_NOMEM; }
            ws->kv1_buf = nk;
            ws->kv1_cap = need_kv1;
        }
        kv1 = ws->kv1_buf;
    } else {
        kv1 = (fx_kv16 *)fx_buddy_alloc(need_kv1 * sizeof(*kv1));
        if (!kv1) { if (own_l1) fx_buddy_free(l1); return FIDX_NOMEM; }
    }

    if (l1_ok) {
        for (uint32_t s = 0; s < 4096u && !oom; ++s) {
            if (l1[s].used)
                emit_key(l1[s].hash, l1[s].mask, blk_bits, fp_bits, B, esc_tag,
                         tag_mask, hot_cut, kv1, &distinct, &kv2, &multi, &kv2_cap, stats, &oom);
        }
        if (own_l1) fx_buddy_free(l1);
        else if (ws && ws->l1_buf) { fx_buddy_free(ws->l1_buf); ws->l1_buf = NULL; }
    } else {
        for (uint32_t i = 0; i < count && !oom;) {
            uint64_t h = entries[i].hash;
            uint64_t mask = 0;
            uint32_t j = i;
            if (blk_bits == 0u) {
                while (j < count && entries[j].hash == h) ++j;
            } else {
                while (j < count && entries[j].hash == h) {
                    mask |= UINT64_C(1) << entries[j].val;
                    ++j;
                }
            }
            emit_key(h, mask, blk_bits, fp_bits, B, esc_tag,
                     tag_mask, hot_cut, kv1, &distinct, &kv2, &multi, &kv2_cap, stats, &oom);
            i = j;
        }
    }
    if (ws) {
        /* entries & page_ends are completely dead once kv1/kv2 are built: release BEFORE
         * fx_ribbon_build16 allocates ribbon_scratch so scratch reuses entries' buddy block (-16 MiB peak)! */
        if (ws->entries) { fx_buddy_free(ws->entries); ws->entries = NULL; ws->entries_cap = 0u; }
        if (ws->page_ends) { fx_buddy_free(ws->page_ends); ws->page_ends = NULL; ws->page_cap = 0u; }
        ws->kv2_buf = kv2;
        ws->kv2_cap = kv2_cap;
        ws->prev_high_card = (distinct > 2048u);
        /* Track distinct hashes for cardinality-gated Global Ribbon ONLY if blk_bits==0 and small. */
        if (ws->global_elig) {
            if (blk_bits != 0u || ws->g_count + distinct > 262144u) {
                ws->global_elig = false;
                fx_buddy_free(ws->g_entries);
                ws->g_entries = NULL;
                ws->g_count = 0u;
                ws->g_cap = 0u;
            } else if (distinct > 0u) {
                size_t need = (size_t)ws->g_count + distinct;
                if (need > ws->g_cap) {
                    size_t ncap = ws->g_cap ? ws->g_cap * 2u : 4096u;
                    while (ncap < need) ncap *= 2u;
                    fx_entry *ng = (fx_entry *)fx_buddy_realloc(ws->g_entries, (size_t)ws->g_count * sizeof(*ng), ncap * sizeof(*ng));
                    if (!ng) {
                        ws->global_elig = false;
                        fx_buddy_free(ws->g_entries); ws->g_entries = NULL; ws->g_count = 0u; ws->g_cap = 0u;
                    } else {
                        ws->g_entries = ng;
                        ws->g_cap = ncap;
                    }
                }
                if (ws->global_elig) {
                    uint32_t gidx = ws->next;
                    for (uint32_t i = 0; i < distinct; ++i)
                        ws->g_entries[ws->g_count++] = (fx_entry){kv1[i].hash, gidx};
                }
            }
        }
    }
    if (oom) { if (!ws) { fx_buddy_free(kv1); fx_buddy_free(kv2); } return FIDX_NOMEM; }
    stats->distinct_keys = distinct;

    uint64_t *r1 = NULL, *r2 = NULL;
    fx_kv16 *bump = NULL;
    uint32_t bump_n = 0u;
    fx_ribbon_desc d1 = {0}, d2 = {0};
    fx_ribbon_scratch *sc = ws ? &ws->scratch : NULL;
    fx_buf *dst1 = ws ? &ws->fuse1 : NULL;
    fx_buf *dst2 = ws ? &ws->fuse2 : NULL;
    size_t save_n1 = dst1 ? dst1->n : 0u;
    size_t save_n2 = dst2 ? dst2->n : 0u;
    bool ok = fx_ribbon_build16(kv1, distinct, fx_r1_bits(blk_bits), sc, dst1, &r1, &d1, &bump, &bump_n);
    if (ws && ws->kv1_buf) { fx_buddy_free(ws->kv1_buf); ws->kv1_buf = NULL; ws->kv1_cap = 0u; }
    else if (!ws) { fx_buddy_free(kv1); kv1 = NULL; }
    if (ok && multi) ok = fx_ribbon_build64(kv2, multi, fx_r2_bits(blk_bits), sc, dst2, &r2, &d2);
    if (!ws) { fx_buddy_free(kv2); }
    if (!ok) {
        if (dst1) dst1->n = save_n1;
        if (dst2) dst2->n = save_n2;
        fx_buddy_free(r1); fx_buddy_free(r2); fx_buddy_free(bump);
        return FIDX_NOMEM;
    }

    layout->r1 = d1;
    layout->r2 = d2;
    layout->blk_bits = blk_bits;
    layout->exact_pages = exact_pages;
    layout->has_bump = (bump_n > 0u);
    stats->fuse_slots = (d1.nblocks + d2.nblocks) * 64u;
    *out_r1 = r1;
    *out_r2 = r2;
    *out_bump = bump;
    *out_bump_n = bump_n;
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
        if (!b->validity && !pipe.sliced) {
            for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
                int32_t next = offs[i + 1u];
                if (next < prev || (uint64_t)next > b->data_size) return false;
                dst[n++] = (fx_entry){fx_xxh3(bytes + (size_t)prev, (size_t)(next - prev), seed), row};
                prev = next;
            }
        } else if (!b->validity) {
            for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
                int32_t next = offs[i + 1u];
                if (next < prev || (uint64_t)next > b->data_size) return false;
                dst[n++] = (fx_entry){fx_hash(bytes + (size_t)prev, (size_t)(next - prev), pipe, seed), row};
                prev = next;
            }
        } else if (!pipe.sliced) {
            for (size_t i = b->start; i < (size_t)end; ++i, ++row) {
                int32_t next = offs[i + 1u];
                if (next < prev || (uint64_t)next > b->data_size) return false;
                if (b->validity[i >> 3] & (1u << (i & 7u)))
                    dst[n++] = (fx_entry){fx_xxh3(bytes + (size_t)prev, (size_t)(next - prev), seed), row};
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
    w->global_elig = (group_count >= 2u && group_count <= 54u);
    *out = w;
    return FIDX_OK;
}

void fidx_col_writer_close(fidx_col_writer *w)
{
    if (!w) return;
    free(w->column); free(w->pipe_text); free(w->rows); free(w->layouts);
    fx_buf_free(&w->fuse1); fx_buf_free(&w->fuse2); fx_buf_free(&w->buckets); fx_buf_free(&w->bumps);
    fx_buddy_free(w->g_entries); fx_buddy_free(w->global_ribbon);
    fx_buddy_free(w->entries);
    fx_buddy_free(w->sort_tmp); fx_buddy_free(w->kv1_buf); fx_buddy_free(w->kv2_buf);
    fx_buddy_free(w->l1_buf);
    fx_ribbon_scratch_free(&w->scratch);
    fx_buddy_free(w->page_ends);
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
        fx_entry *e = (fx_entry *)fx_buddy_realloc(w->entries, 0u, (size_t)rows * sizeof(*e));
        if (!e) { w->poisoned = true; return FIDX_NOMEM; }
        w->entries = e;
        w->entries_cap = rows;
    }
    w->entry_count = 0; w->seen = 0;
    w->page_count = 0;
    w->active = true;
    return FIDX_OK;
}

fidx_status fidx_col_writer_set_pages(fidx_col_writer *w, const uint32_t *page_ends,
                                      uint32_t page_count)
{
    if (!w || w->poisoned || !w->active || (page_count && !page_ends)) return FIDX_INVALID;
    if (!page_count) { w->page_count = 0; return FIDX_OK; }
    uint32_t rows = w->rows[w->next], prev = 0;
    for (uint32_t i = 0; i < page_count; ++i) {
        if (page_ends[i] <= prev || page_ends[i] > rows) return FIDX_INVALID;
        prev = page_ends[i];
    }
    if (prev != rows) return FIDX_INVALID;
    if (w->page_cap < page_count) {
        uint32_t *p = (uint32_t *)fx_buddy_realloc(w->page_ends, 0u, (size_t)page_count * sizeof(*p));
        if (!p) { w->poisoned = true; return FIDX_NOMEM; }
        w->page_ends = p;
        w->page_cap = page_count;
    }
    memcpy(w->page_ends, page_ends, (size_t)page_count * sizeof(*page_ends));
    w->page_count = page_count;
    return FIDX_OK;
}

fidx_status fidx_col_writer_add(fidx_col_writer *w, const void *key, size_t key_size)
{
    if (!w || w->poisoned || !w->active || w->seen == w->rows[w->next] || (!key && key_size))
        return FIDX_INVALID;
    if (key) {
        uint64_t h = !w->pipeline.sliced
                         ? fx_xxh3(key, key_size, w->seed)
                         : fx_hash(key, key_size, w->pipeline, w->seed);
        w->entries[w->entry_count++] = (fx_entry){h, w->seen};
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

static bool append_bump_record(fx_buf *dst, const fx_kv16 *bump, uint32_t bump_n)
{
    if (!bump_n) return true;
    uint8_t hdr[2];
    fx_put16(hdr, (uint16_t)bump_n);
    if (!fx_buf_append(dst, hdr, 2u)) return false;
    for (uint32_t i = 0; i < bump_n; ++i) {
        uint8_t rec[10];
        fx_put64(rec, bump[i].hash);
        fx_put16(rec + 8, bump[i].val);
        if (!fx_buf_append(dst, rec, 10u)) return false;
    }
    return true;
}

fidx_status fidx_col_writer_end(fidx_col_writer *w)
{
    if (!w || w->poisoned || !w->active || w->seen != w->rows[w->next]) return FIDX_INVALID;
    w->active = false;
    uint64_t *r1 = NULL, *r2 = NULL;
    fx_kv16 *bump = NULL;
    uint32_t bump_n = 0u;
    fx_group_layout layout;
    uint32_t bucket_ends[FIDX_BLOCKS];
    fidx_status st = encode_group_entries(w->entries, w->entry_count, w->rows[w->next],
                                          w->page_ends, w->page_count, w,
                                          &layout, &w->stats, &r1, &r2, &bump, &bump_n, bucket_ends);
    if (st == FIDX_OK) {
        /* r1 and r2 were solved directly into w->fuse1 and w->fuse2 (zero temp alloc/memcpy!). */
        uint8_t dv_buf[256];
        size_t bk = layout.exact_pages ? fx_encode_buckets_dv(bucket_ends, fx_num_buckets(layout.blk_bits), dv_buf) : 0u;
        if ((bk && !fx_buf_append(&w->buckets, dv_buf, bk)) ||
            !append_bump_record(&w->bumps, bump, bump_n))
            st = FIDX_NOMEM;
    }
    fx_buddy_free(r1); fx_buddy_free(r2); fx_buddy_free(bump);
    /* RG-scoped scratch release back to O(1) Buddy Allocator (per cmake-foundation memory_fcfd5037):
     * Eliminates 4x concurrent scratch retention across interleaved RG-outer/col-inner writers!
     * Next column's begin() immediately pops the exact same hot L2/L3 buddy pages in ~10 ns. */
    fx_buddy_free(w->entries); w->entries = NULL; w->entries_cap = 0u;
    fx_buddy_free(w->sort_tmp); w->sort_tmp = NULL; w->sort_tmp_cap = 0u;
    fx_buddy_free(w->kv1_buf); w->kv1_buf = NULL; w->kv1_cap = 0u;
    fx_buddy_free(w->kv2_buf); w->kv2_buf = NULL; w->kv2_cap = 0u;
    fx_buddy_free(w->l1_buf); w->l1_buf = NULL;
    fx_ribbon_scratch_free(&w->scratch);
    fx_buddy_free(w->page_ends); w->page_ends = NULL; w->page_cap = 0u;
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
    fx_entry *entries = (fx_entry *)fx_buddy_alloc((size_t)rows * sizeof(*entries));
    if (!entries) return FIDX_NOMEM;
    uint32_t n = 0, seen = 0;
    for (size_t i = 0; i < batch_count; ++i) {
        if (!ingest_batch_into(entries, &n, &seen, rows, w->pipeline, w->seed, &batches[i])) {
            fx_buddy_free(entries); return FIDX_INVALID;
        }
    }
    if (seen != rows) { fx_buddy_free(entries); return FIDX_INVALID; }

    fidx_built_group *bg = calloc(1, sizeof(*bg));
    if (!bg) { fx_buddy_free(entries); return FIDX_NOMEM; }
    bg->group = group;
    uint32_t dummy_ends[FIDX_BLOCKS];
    fidx_status st = encode_group_entries(entries, n, rows, NULL, 0, NULL,
                                          &bg->layout, &bg->stats,
                                          &bg->ribbon1, &bg->ribbon2, &bg->bump, &bg->bump_n, dummy_ends);
    fx_buddy_free(entries);
    if (st != FIDX_OK) { fidx_built_group_free(bg); return st; }
    *out = bg;
    return FIDX_OK;
}

fidx_status fidx_col_writer_append_group(fidx_col_writer *w, const fidx_built_group *g)
{
    if (!w || w->poisoned || w->active || !g || g->group != w->next) return FIDX_INVALID;
    w->global_elig = false;
    size_t b1 = fx_ribbon_bytes(g->layout.r1.nblocks, fx_r1_bits(g->layout.blk_bits));
    size_t b2 = fx_ribbon_bytes(g->layout.r2.nblocks, fx_r2_bits(g->layout.blk_bits));
    if (!fx_buf_append(&w->fuse1, g->ribbon1, b1) || !fx_buf_append(&w->fuse2, g->ribbon2, b2) ||
        !append_bump_record(&w->bumps, g->bump, g->bump_n)) {
        w->poisoned = true; return FIDX_NOMEM;
    }
    w->layouts[w->next++] = g->layout;
    w->stats = g->stats;
    return FIDX_OK;
}

void fidx_built_group_free(fidx_built_group *g)
{
    if (!g) return;
    fx_buddy_free(g->ribbon1); fx_buddy_free(g->ribbon2); fx_buddy_free(g->bump); free(g);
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
            free(sorted); return FIDX_INVALID;
        }
    }

    /* Cardinality-gated Global Ribbon (#3): for blk_bits==0 columns with groups in [2..54],
     * replace G redundant per-RG Ribbons with 1 file-level Global Ribbon (fp9 | rg_mask)
     * ONLY when cross-RG key reuse saves >=15% storage (strict cardinality gate!). */
    for (size_t i = 0; i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        fx_buddy_free(w->global_ribbon);
        w->global_ribbon = NULL;
        w->global_desc = (fx_ribbon_desc){0};
        if (!w->global_elig || !w->g_count || !w->fuse1.n || groups < 2u || groups > 54u) continue;
        if (!sort_entries(w->g_entries, w->g_count, &w->sort_tmp, &w->sort_tmp_cap)) continue;
        uint32_t d_file = 0u;
        for (uint32_t j = 0; j < w->g_count; ) {
            uint64_t h = w->g_entries[j].hash;
            while (j < w->g_count && w->g_entries[j].hash == h) ++j;
            ++d_file;
        }
        uint32_t g_rbits = fx_fp_bits(0u) + groups;
        uint32_t est_nb = ((uint32_t)((double)d_file * 1.038) + 128u + 63u) / 64u;
        if (est_nb < 3u) est_nb = 3u;
        size_t est_bytes = fx_ribbon_bytes(est_nb, g_rbits);
        if (est_bytes * 100u >= w->fuse1.n * 85u) continue; /* Cardinality gate: reuse too low! */

        fx_kv64 *gkv = (fx_kv64 *)fx_buddy_alloc((size_t)d_file * sizeof(*gkv));
        if (!gkv) continue;
        uint32_t fp_bits = fx_fp_bits(0u);
        uint32_t out_n = 0u;
        for (uint32_t j = 0; j < w->g_count; ) {
            uint64_t h = w->g_entries[j].hash;
            uint64_t rmask = 0u;
            while (j < w->g_count && w->g_entries[j].hash == h) {
                rmask |= UINT64_C(1) << w->g_entries[j].val;
                ++j;
            }
            gkv[out_n++] = (fx_kv64){h, ((uint64_t)fx_fp(h, fp_bits) << groups) | rmask};
        }
        uint64_t *gr = NULL;
        fx_ribbon_desc gd = {0};
        if (fx_ribbon_build64(gkv, out_n, g_rbits, &w->scratch, NULL, &gr, &gd)) {
            size_t g_bytes = fx_ribbon_bytes(gd.nblocks, g_rbits);
            if (g_bytes < w->fuse1.n) {
                w->global_ribbon = gr;
                w->global_desc = gd;
            } else {
                fx_buddy_free(gr);
            }
        }
        fx_buddy_free(gkv);
    }

    fx_buf col_sec = {0};
    uint64_t f_total = 0, o_total = 0, b_total = 0, bmp_total = 0, glob_total = 0;
    for (size_t i = 0; i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        bool use_glob = (w->global_ribbon != NULL);
        size_t nlen = strlen(w->column), plen = strlen(w->pipe_text);
        uint8_t pref[FX_COL_PREFIX];
        fx_put64(pref + 0, w->seed);
        fx_put16(pref + 8, (uint16_t)nlen);
        fx_put16(pref + 10, (uint16_t)plen);
        fx_put32(pref + 12, use_glob ? FX_COL_FLAG_GLOBAL : 0u);
        fx_put32(pref + 16, use_glob ? w->global_desc.nblocks : (uint32_t)w->buckets.n);
        fx_put32(pref + 20, use_glob ? w->global_desc.seed : (uint32_t)w->bumps.n);
        if (!fx_buf_append(&col_sec, pref, sizeof(pref)) ||
            !fx_buf_append(&col_sec, w->column, nlen) ||
            !fx_buf_append(&col_sec, w->pipe_text, plen)) {
            fx_buf_free(&col_sec); free(sorted); return FIDX_NOMEM;
        }
        for (uint32_t g = 0; g < groups; ++g) {
            const fx_group_layout *gl = &w->layouts[g];
            uint32_t r1_nb = use_glob ? 0u : gl->r1.nblocks;
            uint32_t r1_sd = use_glob ? 0u : (gl->r1.seed & FX_SEED_MASK);
            bool has_bmp = (!use_glob) && gl->has_bump;
            uint32_t seed_bits = ((uint32_t)gl->blk_bits << 24) |
                                 (has_bmp ? FX_FLAG_HAS_BUMP : 0u) |
                                 (gl->exact_pages ? FX_FLAG_EXACT_PAGES : 0u) |
                                 r1_sd;
            uint8_t gd[FX_GROUP_DESC];
            fx_put32(gd + 0,  r1_nb);
            fx_put32(gd + 4,  seed_bits);
            fx_put32(gd + 8,  gl->r2.nblocks);
            fx_put32(gd + 12, gl->r2.seed);
            if (!fx_buf_append(&col_sec, gd, sizeof(gd))) {
                fx_buf_free(&col_sec); free(sorted); return FIDX_NOMEM;
            }
        }
        if (use_glob) {
            glob_total += fx_ribbon_bytes(w->global_desc.nblocks, fx_fp_bits(0u) + groups);
        } else {
            f_total += w->fuse1.n;
            bmp_total += w->bumps.n;
        }
        o_total += w->fuse2.n;
        b_total += w->buckets.n;
    }

    fidx_section_info secs[8];
    uint32_t sc = 0;
    uint64_t rows_bytes = (uint64_t)groups * 4u;
    secs[sc++] = (fidx_section_info){FIDX_SEC_ROWS,     0, 0, rows_bytes};
    secs[sc++] = (fidx_section_info){FIDX_SEC_COLUMNS,  0, 0, col_sec.n};
    if (b_total) secs[sc++] = (fidx_section_info){FIDX_SEC_BUCKETS, 0, 0, b_total};
    if (bmp_total) secs[sc++] = (fidx_section_info){FIDX_SEC_BUMP, 0, 0, bmp_total};
    if (glob_total) secs[sc++] = (fidx_section_info){FIDX_SEC_GLOBAL, 0, 0, glob_total};
    secs[sc++] = (fidx_section_info){FIDX_SEC_RIBBON1,  0, 0, f_total};
    secs[sc++] = (fidx_section_info){FIDX_SEC_RIBBON2,  0, 0, o_total};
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

    uint8_t sec_raw[8 * FX_SEC_ENTRY];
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
        fx_buf_free(&col_sec); free(sorted); return FIDX_IO;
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
    if (fd < 0) { close(parent); fx_buf_free(&col_sec); free(sorted); return FIDX_IO; }

    uint32_t crc = 0;
    bool ok = write_all(fd, hdr, sizeof(hdr), &crc) &&
              write_all(fd, sec_raw, (size_t)sc * FX_SEC_ENTRY, &crc);
    if (ok && rows_bytes) ok = write_all(fd, (const uint8_t *)rows, (size_t)rows_bytes, &crc);
    if (ok && col_sec.n) ok = write_all(fd, col_sec.p, col_sec.n, &crc);
    /* Prefix-resident compressed sections (all inside the single 16 KiB fidx_open pread!):
     * 1. Delta+Varint BUCKETS (~2.5 KiB)
     * 2. BuRR BUMP overflow (~2-3 KiB across all cols)
     * 3. Cardinality-gated GLOBAL Ribbon (e.g. domain compressed 3-5x -> 1 pread Q2!) */
    if (ok && b_total) {
        for (size_t i = 0; ok && i < column_count; ++i)
            if (sorted[i]->buckets.n) ok = write_all(fd, sorted[i]->buckets.p, sorted[i]->buckets.n, &crc);
    }
    if (ok && bmp_total) {
        for (size_t i = 0; ok && i < column_count; ++i)
            if (!sorted[i]->global_ribbon && sorted[i]->bumps.n)
                ok = write_all(fd, sorted[i]->bumps.p, sorted[i]->bumps.n, &crc);
    }
    if (ok && glob_total) {
        for (size_t i = 0; ok && i < column_count; ++i) {
            fidx_col_writer *w = sorted[i];
            if (w->global_ribbon) {
                size_t gb = fx_ribbon_bytes(w->global_desc.nblocks, fx_fp_bits(0u) + groups);
                ok = write_all(fd, (const uint8_t *)w->global_ribbon, gb, &crc);
            }
        }
    }
    /* Write RIBBON1 in three contiguous tiers (skipping columns promoted to GLOBAL):
     * Tier 1a: tiny RGs (< FX_TINY_BLOCKS) from striped cols
     * Tier 1b: small cols (<= FX_STRIPE_MIN)
     * Tier 2:  256 proportional stripes with per-stripe [FP | BLK] bit-plane separation! */
    const size_t wcap = 262144u;
    uint8_t *wbuf = (uint8_t *)fx_buddy_alloc(wcap);
    size_t *g_off = groups ? (size_t *)fx_buddy_alloc((size_t)groups * sizeof(*g_off)) : NULL;
    if (!wbuf || (groups && !g_off)) ok = false;
    /* Tier 1a: tiny RGs (< FX_TINY_BLOCKS blocks) from striped columns */
    for (size_t i = 0; ok && i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        if (w->global_ribbon || w->fuse1.n <= FX_STRIPE_MIN) continue;
        size_t pos = 0;
        for (uint32_t g = 0; ok && g < groups; ++g) {
            size_t b1 = fx_ribbon_bytes(w->layouts[g].r1.nblocks, fx_r1_bits(w->layouts[g].blk_bits));
            if (w->layouts[g].r1.nblocks > 0u && w->layouts[g].r1.nblocks < FX_TINY_BLOCKS)
                ok = write_all(fd, w->fuse1.p + pos, b1, &crc);
            pos += b1;
        }
    }
    /* Tier 1b: small columns (<= FX_STRIPE_MIN) */
    for (size_t i = 0; ok && i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        if (!w->global_ribbon && w->fuse1.n > 0u && w->fuse1.n <= FX_STRIPE_MIN)
            ok = write_all(fd, w->fuse1.p, w->fuse1.n, &crc);
    }
    /* Tier 2: 256 proportional stripes of full RGs (>= FX_TINY_BLOCKS) with per-stripe
     * progressive bit-plane separation: [FP planes of all RGs | BLK planes of all RGs]. */
    for (size_t i = 0; ok && i < column_count; ++i) {
        fidx_col_writer *w = sorted[i];
        if (w->global_ribbon || w->fuse1.n <= FX_STRIPE_MIN) continue;
        size_t pos = 0;
        for (uint32_t g = 0; g < groups; ++g) {
            g_off[g] = pos;
            pos += fx_ribbon_bytes(w->layouts[g].r1.nblocks, fx_r1_bits(w->layouts[g].blk_bits));
        }
        size_t wfill = 0;
        for (uint32_t k = 0; ok && k < FX_STRIPES; ++k) {
            /* Sub-pass A: FP planes (high fp_bits planes) for all full RGs in stripe k */
            for (uint32_t g = 0; ok && g < groups; ++g) {
                uint32_t nb = w->layouts[g].r1.nblocks;
                if (nb < FX_TINY_BLOCKS) continue;
                uint32_t tblks = nb + 1u;
                uint32_t s0 = fx_stripe_start(tblks, k);
                uint32_t s1 = fx_stripe_start(tblks, k + 1u);
                if (s1 <= s0) continue;
                uint8_t bb = w->layouts[g].blk_bits;
                uint32_t fp_bits = fx_fp_bits(bb);
                size_t blk_bytes = (size_t)(fp_bits + bb) * 8u;
                size_t fp_bytes = (size_t)fp_bits * 8u;
                size_t fp_disp = (size_t)bb * 8u;
                size_t need = (size_t)(s1 - s0) * fp_bytes;
                if (wfill + need > wcap) {
                    if (wfill) { ok = write_all(fd, wbuf, wfill, &crc); wfill = 0; }
                }
                const uint8_t *src = w->fuse1.p + g_off[g] + (size_t)s0 * blk_bytes + fp_disp;
                if (ok && bb == 0u) {
                    if (need > wcap) ok = write_all(fd, src, need, &crc);
                    else { memcpy(wbuf + wfill, src, need); wfill += need; }
                } else if (ok) {
                    for (uint32_t b = s0; b < s1; ++b, src += blk_bytes) {
                        if (wfill + fp_bytes > wcap) {
                            ok = write_all(fd, wbuf, wfill, &crc);
                            wfill = 0;
                            if (!ok) break;
                        }
                        memcpy(wbuf + wfill, src, fp_bytes);
                        wfill += fp_bytes;
                    }
                }
            }
            /* Sub-pass B: BLK planes (low blk_bits planes) for all full RGs in stripe k */
            for (uint32_t g = 0; ok && g < groups; ++g) {
                uint32_t nb = w->layouts[g].r1.nblocks;
                uint8_t bb = w->layouts[g].blk_bits;
                if (nb < FX_TINY_BLOCKS || bb == 0u) continue;
                uint32_t tblks = nb + 1u;
                uint32_t s0 = fx_stripe_start(tblks, k);
                uint32_t s1 = fx_stripe_start(tblks, k + 1u);
                if (s1 <= s0) continue;
                uint32_t fp_bits = fx_fp_bits(bb);
                size_t blk_bytes = (size_t)(fp_bits + bb) * 8u;
                size_t bk_bytes = (size_t)bb * 8u;
                size_t need = (size_t)(s1 - s0) * bk_bytes;
                if (wfill + need > wcap) {
                    if (wfill) { ok = write_all(fd, wbuf, wfill, &crc); wfill = 0; }
                }
                const uint8_t *src = w->fuse1.p + g_off[g] + (size_t)s0 * blk_bytes;
                for (uint32_t b = s0; ok && b < s1; ++b, src += blk_bytes) {
                    if (wfill + bk_bytes > wcap) {
                        ok = write_all(fd, wbuf, wfill, &crc);
                        wfill = 0;
                        if (!ok) break;
                    }
                    memcpy(wbuf + wfill, src, bk_bytes);
                    wfill += bk_bytes;
                }
            }
        }
        if (ok && wfill) ok = write_all(fd, wbuf, wfill, &crc);
    }
    fx_buddy_free(wbuf);
    fx_buddy_free(g_off);
    for (size_t i = 0; ok && i < column_count; ++i)
        if (sorted[i]->fuse2.n) ok = write_all(fd, sorted[i]->fuse2.p, sorted[i]->fuse2.n, &crc);
    if (ok && page_map_size) ok = write_all(fd, (const uint8_t *)page_map, page_map_size, &crc);

    uint8_t trailer[FX_CRC_BYTES];
    fx_put32(trailer, crc);
    uint32_t dummy = 0;
    if (ok) ok = write_all(fd, trailer, sizeof(trailer), &dummy) && sync_fd(fd);
    close(fd);
    if (ok) ok = (renameat(parent, tmp, parent, base) == 0) && sync_fd(parent);
    if (!ok) unlinkat(parent, tmp, 0);
    close(parent);
    fx_buf_free(&col_sec);
    free(sorted);
    return ok ? FIDX_OK : FIDX_IO;
}
