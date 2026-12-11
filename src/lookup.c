#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    uint64_t r1_off;
    uint64_t r2_off;
    uint64_t bucket_off;
    uint64_t bump_off;
    uint16_t bump_count;
    uint8_t bucket_len;
    fx_ribbon_desc r1;
    fx_ribbon_desc r2;
    uint8_t blk_bits;
    bool exact_pages;
} fx_group_view;

typedef struct {
    const char *name;
    uint16_t name_len;
    fx_pipeline pipeline;
    uint64_t seed;
    const uint8_t *desc_ptr;
    uint64_t r1_small_off;
    uint64_t r1_small_size;
    uint64_t r1_stripe_off;
    uint64_t r1_stripe_size;
    uint64_t r2_off;
    uint64_t bk_off;
    uint64_t bk_size;
    uint64_t bump_off;
    uint64_t bump_size;
    uint64_t global_off;
    uint64_t global_size;
    fx_ribbon_desc global_desc;
    uint64_t distinct_est;
    uint32_t avg_blk_bits;
    bool is_global;
    bool striped;
} fx_col_meta;

#define FX_OPEN_INLINE 12288u

struct fidx_file {
    int fd;
    size_t file_size;
    uint8_t *meta_buf; /* Holds [0 .. meta_size): header, sections, ROWS, COLUMNS, BUCKETS, BUMP, GLOBAL, Tier 1a */
    size_t meta_size;
    uint8_t source[FIDX_SOURCE_BYTES];
    uint32_t group_count;
    uint32_t col_count;
    uint32_t sec_count;
    fidx_section_info sections_inline[8];
    fidx_section_info *sections;
    const uint32_t *rows;
    fx_col_meta cols_inline[8];
    fx_col_meta *cols;
    uint64_t page_map_off;
    size_t page_map_size;
    uint8_t meta_inline[FX_OPEN_INLINE];
};

struct fidx_reader {
    const fidx_file *file;
    const fx_col_meta *col;
    fx_group_view *groups;
    const uint8_t *r1_small;   /* Tier 1 contiguous prefix or Global Ribbon (meta_buf or inline alloc) */
    uint8_t *stripe_buf;       /* Reusable buffer for 1-pread striped window (Tier 2 FP or full) */
    size_t stripe_buf_cap;
    uint64_t win_off;          /* Relative to col->r1_stripe_off */
    size_t win_len;
    uint8_t *blk_buf;          /* Lazy adjacent BLK buffer for single-stripe hits (0 preads on miss!) */
    size_t blk_buf_cap;
    uint64_t blk_win_off;
    size_t blk_win_len;
    uint64_t pending_blk_off;
    size_t pending_blk_len;
    uint32_t cached_k[2];
    uint64_t cached_s_off[2];
    uint64_t cached_s_fp_end[2];
    uint64_t cached_s_end[2];
    uint64_t *cached_g_fp_off[2];  /* [2][group_count], allocated inline when striped */
    uint64_t *cached_g_blk_off[2]; /* [2][group_count], allocated inline when striped */
    uint8_t cache_next;
    bool striped;
    bool glob_cached;
    uint64_t glob_hash;
    uint64_t glob_mask;
};

static bool pread_all(int fd, void *buf, size_t n, uint64_t off)
{
    uint8_t *p = (uint8_t *)buf;
    while (n) {
        ssize_t r = pread(fd, p, n, (off_t)off);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        p += (size_t)r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return true;
}

static bool verify_fd_crc(int fd, size_t body)
{
    uint8_t *buf = (uint8_t *)fx_buddy_alloc(262144u);
    if (!buf) return false;
    uint32_t crc = 0;
    uint64_t off = 0;
    size_t rem = body;
    while (rem) {
        size_t chunk = rem > 262144u ? 262144u : rem;
        if (!pread_all(fd, buf, chunk, off)) { fx_buddy_free(buf); return false; }
        crc = fx_crc32c(crc, buf, chunk);
        off += chunk;
        rem -= chunk;
    }
    uint8_t trailer[FX_CRC_BYTES];
    bool ok = pread_all(fd, trailer, sizeof(trailer), body) && (crc == fx_u32(trailer));
    fx_buddy_free(buf);
    return ok;
}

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
    size_t body = fsize - FX_CRC_BYTES;
    uint8_t hdr[FX_HEADER_BYTES];
    bool ok = pread_all(fd, hdr, sizeof(hdr), 0u) &&
              memcmp(hdr, FIDX_MAGIC, 4) == 0 &&
              fx_u32(hdr + 4) == FIDX_VERSION &&
              fx_u64(hdr + 48) == (uint64_t)body &&
              verify_fd_crc(fd, body);
    close(fd);
    return ok ? FIDX_OK : FIDX_CORRUPT;
}

static bool ensure_meta_bytes(fidx_file *f, size_t need)
{
    if (need <= f->meta_size) return true;
    uint8_t *nb;
    if (f->meta_buf == f->meta_inline) {
        nb = (uint8_t *)fx_buddy_alloc(need);
        if (!nb) return false;
        memcpy(nb, f->meta_inline, f->meta_size);
    } else {
        nb = (uint8_t *)fx_buddy_realloc(f->meta_buf, f->meta_size, need);
        if (!nb) return false;
    }
    f->meta_buf = nb;
    if (!pread_all(f->fd, f->meta_buf + f->meta_size, need - f->meta_size, f->meta_size))
        return false;
    f->meta_size = need;
    return true;
}

fidx_status fidx_open(fidx_file **out, const char *path,
                      const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !*path || (flags != FIDX_OPEN_FAST && flags != FIDX_OPEN_VERIFY))
        return FIDX_INVALID;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < FX_HEADER_BYTES + FX_CRC_BYTES) {
        close(fd); return FIDX_CORRUPT;
    }
    size_t fsize = (size_t)st.st_size;
    size_t body = fsize - FX_CRC_BYTES;

    /* 1 single heap alloc + 1 single pread of up to 12 KiB captures header + sections + ROWS +
     * COLUMNS + BUCKETS + BUMP + leading overlap of GLOBAL/Tier 1a! */
    fidx_file *f = (fidx_file *)fx_buddy_alloc(sizeof(*f));
    if (!f) { close(fd); return FIDX_NOMEM; }
    f->fd = fd;
    f->file_size = fsize;
    f->meta_buf = f->meta_inline;
    f->meta_size = fsize < FX_OPEN_INLINE ? fsize : FX_OPEN_INLINE;
    f->group_count = 0;
    f->col_count = 0;
    f->sec_count = 0;
    f->sections = NULL;
    f->rows = NULL;
    f->cols = NULL;
    f->page_map_off = 0;
    f->page_map_size = 0;

    if (!pread_all(fd, f->meta_buf, f->meta_size, 0u)) { fidx_close(f); return FIDX_IO; }

    if (memcmp(f->meta_buf, FIDX_MAGIC, 4) != 0 || fx_u32(f->meta_buf + 4) != FIDX_VERSION ||
        fx_u32(f->meta_buf + 8) != 0u || fx_u64(f->meta_buf + 48) != (uint64_t)body) {
        fidx_close(f); return FIDX_CORRUPT;
    }
    if (flags == FIDX_OPEN_VERIFY && !verify_fd_crc(fd, body)) {
        fidx_close(f); return FIDX_CORRUPT;
    }
    if (source && memcmp(f->meta_buf + 16, source, FIDX_SOURCE_BYTES) != 0) {
        fidx_close(f); return FIDX_MISMATCH;
    }

    uint32_t sc = fx_u32(f->meta_buf + 12), gc = fx_u32(f->meta_buf + 56), cc = fx_u32(f->meta_buf + 60);
    if (!sc || sc > 256u || gc > FIDX_MAX_GROUPS || !cc || cc > FIDX_MAX_COLUMNS ||
        FX_HEADER_BYTES + (uint64_t)sc * FX_SEC_ENTRY > body) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    size_t sec_end = FX_HEADER_BYTES + (size_t)sc * FX_SEC_ENTRY;
    if (!ensure_meta_bytes(f, sec_end)) { fidx_close(f); return FIDX_IO; }

    memcpy(f->source, source ? source : (f->meta_buf + 16), FIDX_SOURCE_BYTES);
    f->group_count = gc;
    f->col_count = cc;
    f->sec_count = sc;
    f->sections = (sc <= 8u) ? f->sections_inline : (fidx_section_info *)fx_buddy_alloc((size_t)sc * sizeof(*f->sections));
    f->cols = (cc <= 8u) ? f->cols_inline : (fx_col_meta *)fx_buddy_alloc((size_t)cc * sizeof(*f->cols));
    if (!f->sections || !f->cols) { fidx_close(f); return FIDX_NOMEM; }

    const fidx_section_info *s_rows = NULL, *s_cols = NULL, *s_r1 = NULL, *s_r2 = NULL;
    const fidx_section_info *s_bkts = NULL, *s_bump = NULL, *s_glob = NULL, *s_pmap = NULL;
    for (uint32_t i = 0; i < sc; ++i) {
        const uint8_t *e = f->meta_buf + FX_HEADER_BYTES + (size_t)i * FX_SEC_ENTRY;
        fidx_section_info *si = &f->sections[i];
        si->type   = fx_u32(e + 0);
        si->flags  = fx_u32(e + 4);
        si->offset = fx_u64(e + 8);
        si->size   = fx_u64(e + 16);
        if (si->offset > body || si->size > body - si->offset) {
            fidx_close(f); return FIDX_CORRUPT;
        }
        switch (si->type) {
        case FIDX_SEC_ROWS:     s_rows = si; break;
        case FIDX_SEC_COLUMNS:  s_cols = si; break;
        case FIDX_SEC_RIBBON1:  s_r1   = si; break;
        case FIDX_SEC_RIBBON2:  s_r2   = si; break;
        case FIDX_SEC_BUCKETS:  s_bkts = si; break;
        case FIDX_SEC_BUMP:     s_bump = si; break;
        case FIDX_SEC_GLOBAL:   s_glob = si; break;
        case FIDX_SEC_PAGE_MAP: s_pmap = si; break;
        default: break;
        }
    }
    if (!s_rows || !s_cols || !s_r1 || !s_r2 || s_rows->size != (uint64_t)gc * 4u) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    uint64_t meta_end = s_rows->offset + s_rows->size;
    if (s_cols->offset + s_cols->size > meta_end) meta_end = s_cols->offset + s_cols->size;
    if (s_bkts && s_bkts->offset + s_bkts->size > meta_end) meta_end = s_bkts->offset + s_bkts->size;
    if (s_bump && s_bump->offset + s_bump->size > meta_end) meta_end = s_bump->offset + s_bump->size;
    if (!ensure_meta_bytes(f, (size_t)meta_end)) { fidx_close(f); return FIDX_IO; }

    f->rows = (const uint32_t *)(const void *)(f->meta_buf + s_rows->offset);
    if (s_pmap) {
        f->page_map_off = s_pmap->offset;
        f->page_map_size = (size_t)s_pmap->size;
    }

    const uint8_t *cp = f->meta_buf + s_cols->offset, *cend = cp + s_cols->size;
    uint64_t r1_total = 0, total_small = 0;
    uint64_t r2_off = s_r2->offset;
    uint64_t r2_end = s_r2->offset + s_r2->size;
    uint64_t bk_off = s_bkts ? s_bkts->offset : 0u;
    uint64_t bk_end = s_bkts ? s_bkts->offset + s_bkts->size : 0u;
    uint64_t bmp_off = s_bump ? s_bump->offset : 0u;
    uint64_t bmp_end = s_bump ? s_bump->offset + s_bump->size : 0u;
    uint64_t glb_off = s_glob ? s_glob->offset : 0u;
    uint64_t glb_end = s_glob ? s_glob->offset + s_glob->size : 0u;

    for (uint32_t c = 0; c < cc; ++c) {
        if ((size_t)(cend - cp) < FX_COL_PREFIX) { fidx_close(f); return FIDX_CORRUPT; }
        uint64_t seed = fx_u64(cp + 0);
        uint16_t nlen = fx_u16(cp + 8), plen = fx_u16(cp + 10);
        uint32_t cflags = fx_u32(cp + 12);
        uint32_t glb_nb = fx_u32(cp + 16), glb_sd = fx_u32(cp + 20);
        cp += FX_COL_PREFIX;
        size_t need = (size_t)nlen + plen + (size_t)gc * FX_GROUP_DESC;
        if (!nlen || nlen > FX_COLUMN_MAX || !plen || plen > FX_PIPE_MAX ||
            (size_t)(cend - cp) < need) {
            fidx_close(f); return FIDX_CORRUPT;
        }
        fx_pipeline pipe;
        if (plen == 4u && memcmp(cp + nlen, "h(r)", 4u) == 0) {
            pipe = (fx_pipeline){false, 0, 0u};
        } else {
            char pipe_buf[FX_PIPE_MAX + 1];
            memcpy(pipe_buf, cp + nlen, plen);
            pipe_buf[plen] = '\0';
            if (!fx_parse_pipeline(pipe_buf, &pipe)) { fidx_close(f); return FIDX_CORRUPT; }
        }

        bool is_glob = (cflags & FX_COL_FLAG_GLOBAL) != 0u;
        uint64_t glb_sz = 0u, col_bk_sz = 0u, col_bmp_sz = 0u;
        if (is_glob) {
            if (gc < 2u || gc > 54u || glb_nb < 2u) { fidx_close(f); return FIDX_CORRUPT; }
            glb_sz = fx_ribbon_bytes(glb_nb, fx_fp_bits(0u) + gc);
            if (glb_sz > glb_end - glb_off) { fidx_close(f); return FIDX_CORRUPT; }
        } else {
            col_bk_sz = glb_nb;
            col_bmp_sz = glb_sd;
            if (col_bk_sz > bk_end - bk_off || col_bmp_sz > bmp_end - bmp_off) {
                fidx_close(f); return FIDX_CORRUPT;
            }
        }

        f->cols[c].name = (const char *)cp;
        f->cols[c].name_len = nlen;
        f->cols[c].pipeline = pipe;
        f->cols[c].seed = seed;
        cp += nlen + plen;
        f->cols[c].desc_ptr = cp;
        f->cols[c].r2_off = r2_off;
        f->cols[c].bk_off = bk_off;
        f->cols[c].bk_size = col_bk_sz;
        f->cols[c].bump_off = bmp_off;
        f->cols[c].bump_size = col_bmp_sz;
        f->cols[c].is_global = is_glob;
        f->cols[c].global_off = glb_off;
        f->cols[c].global_size = glb_sz;
        f->cols[c].global_desc = is_glob ? (fx_ribbon_desc){glb_nb, glb_sd} : (fx_ribbon_desc){0, 0};
        glb_off += glb_sz;
        bk_off += col_bk_sz;
        bmp_off += col_bmp_sz;

        uint64_t col_r1 = 0, col_tiny = 0, col_r1_blocks = 0;
        uint32_t bb_sum = 0u, bb_cnt = 0u;
        for (uint32_t g = 0; g < gc; ++g) {
            uint32_t r1_nb = fx_u32(cp + 0), r1_sb = fx_u32(cp + 4);
            uint32_t r2_nb = fx_u32(cp + 8);
            cp += FX_GROUP_DESC;
            uint8_t bb = (uint8_t)(r1_sb >> 24);
            bool ex_pages = (r1_sb & FX_FLAG_EXACT_PAGES) != 0u;
            bool has_bump = (r1_sb & FX_FLAG_HAS_BUMP) != 0u;
            if ((bb != 0u && (bb < 2u || bb > 6u)) ||
                (r1_nb && r1_nb < 2u) ||
                (r2_nb && (r2_nb < 2u || bb == 0u)) ||
                (ex_pages && bb == 0u) ||
                (is_glob && (r1_nb != 0u || has_bump))) {
                fidx_close(f); return FIDX_CORRUPT;
            }
            uint64_t b1 = fx_ribbon_bytes(r1_nb, fx_r1_bits(bb));
            uint64_t b2 = fx_ribbon_bytes(r2_nb, fx_r2_bits(bb));
            if (b1 > s_r1->size - r1_total || b2 > r2_end - r2_off) {
                fidx_close(f); return FIDX_CORRUPT;
            }
            r1_total += b1;
            col_r1 += b1;
            col_r1_blocks += r1_nb;
            if (r1_nb > 0u) { bb_sum += bb; ++bb_cnt; }
            if (r1_nb > 0u && r1_nb < FX_TINY_BLOCKS) col_tiny += b1;
            r2_off += b2;
        }
        bool col_striped = (!is_glob) && (col_r1 > FX_STRIPE_MIN);
        f->cols[c].striped = col_striped;
        f->cols[c].r1_small_size = col_striped ? col_tiny : col_r1;
        f->cols[c].r1_stripe_size = col_striped ? (col_r1 - col_tiny) : 0u;
        f->cols[c].distinct_est = is_glob ? ((uint64_t)glb_nb * 62u) : (col_r1_blocks * 62u);
        f->cols[c].avg_blk_bits = (is_glob || !bb_cnt) ? 0u : (bb_sum / bb_cnt);
        total_small += f->cols[c].r1_small_size;
    }
    if (cp != cend || r1_total != s_r1->size || r2_off != r2_end ||
        bk_off != bk_end || bmp_off != bmp_end || glb_off != glb_end) {
        fidx_close(f); return FIDX_CORRUPT;
    }

    /* Assign Tier 1a (tiny RGs from striped cols), Tier 1b (small cols), and Tier 2 (256-stripe body). */
    uint64_t total_tiny = 0;
    for (uint32_t c = 0; c < cc; ++c)
        if (f->cols[c].striped) total_tiny += f->cols[c].r1_small_size;
    uint64_t t1a_off = s_r1->offset;
    uint64_t t1b_off = s_r1->offset + total_tiny;
    uint64_t t2_off  = s_r1->offset + total_small;
    for (uint32_t c = 0; c < cc; ++c) {
        if (f->cols[c].striped) {
            f->cols[c].r1_small_off = t1a_off;
            t1a_off += f->cols[c].r1_small_size;
        } else {
            f->cols[c].r1_small_off = t1b_off;
            t1b_off += f->cols[c].r1_small_size;
        }
        f->cols[c].r1_stripe_off = t2_off;
        t2_off += f->cols[c].r1_stripe_size;
    }

    *out = f;
    return FIDX_OK;
}

fidx_status fidx_open_parquet(fidx_file **out, const char *sidecar_path,
                              const char *parquet_path, fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!sidecar_path || !*sidecar_path || !parquet_path || !*parquet_path)
        return FIDX_INVALID;
    uint8_t source[FIDX_SOURCE_BYTES];
    fidx_status st = fidx_parquet_identity(parquet_path, source);
    if (st != FIDX_OK) return st;
    return fidx_open(out, sidecar_path, source, flags);
}

void fidx_close(fidx_file *f)
{
    if (!f) return;
    if (f->fd >= 0) close(f->fd);
    if (f->cols && f->cols != f->cols_inline) fx_buddy_free(f->cols);
    if (f->sections && f->sections != f->sections_inline) fx_buddy_free(f->sections);
    if (f->meta_buf && f->meta_buf != f->meta_inline) fx_buddy_free(f->meta_buf);
    fx_buddy_free(f);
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
    if (!f->page_map_size) return FIDX_UNAVAILABLE;
    *out_size = f->page_map_size;
    if (out_cap < f->page_map_size) return FIDX_NOMEM;
    return pread_all(f->fd, out_buf, f->page_map_size, f->page_map_off) ? FIDX_OK : FIDX_IO;
}

static int cmp_col_name(const fx_col_meta *c, const char *name, size_t len)
{
    size_t m = c->name_len < len ? c->name_len : len;
    int d = memcmp(c->name, name, m);
    if (d != 0) return d;
    return (c->name_len > len) - (c->name_len < len);
}

static const fx_col_meta *find_col_meta(const fidx_file *f, const char *column)
{
    if (!f || !column || !*column) return NULL;
    size_t clen = strlen(column);
    uint32_t lo = 0, hi = f->col_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        int cmp = cmp_col_name(&f->cols[mid], column, clen);
        if (cmp == 0) return &f->cols[mid];
        if (cmp < 0) lo = mid + 1u; else hi = mid;
    }
    return NULL;
}

fidx_status fidx_column_stats(const fidx_file *f, const char *column, fidx_col_stats *out)
{
    if (!f || !column || !*column || !out) return FIDX_INVALID;
    const fx_col_meta *col = find_col_meta(f, column);
    if (!col) return FIDX_MISMATCH;
    *out = (fidx_col_stats){
        .distinct_est = col->distinct_est,
        .avg_blk_bits = col->avg_blk_bits,
        .is_global    = col->is_global ? 1u : 0u,
        .striped      = col->striped ? 1u : 0u
    };
    return FIDX_OK;
}

fidx_status fidx_column(const fidx_file *f, const char *column, fidx_reader **out)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!f || !column || !*column) return FIDX_INVALID;
    size_t clen = strlen(column);
    uint32_t lo = 0, hi = f->col_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        int cmp = cmp_col_name(&f->cols[mid], column, clen);
        if (cmp == 0) {
            const fx_col_meta *col = &f->cols[mid];
            uint32_t gc = f->group_count;
            bool striped = col->striped;
            bool is_glob = col->is_global;
            uint64_t pref_off = is_glob ? col->global_off : col->r1_small_off;
            uint64_t pref_sz  = is_glob ? col->global_size : col->r1_small_size;
            bool small_in_meta = (pref_off + pref_sz <= f->meta_size);
            size_t grp_bytes = is_glob ? 0u : ((size_t)gc * (sizeof(fx_group_view) + (striped ? 4u * sizeof(uint64_t) : 0u)));
            /* For GLOBAL columns not fully in meta_buf, leave r1_small=NULL so global_query_rg_mask()
             * does a 3-block stack pread (~600 B) instead of loading the full 22 KiB GLOBAL section! */
            size_t r1_inline = (!is_glob && !small_in_meta && pref_sz) ? (size_t)pref_sz : 0u;
            size_t sz = sizeof(fidx_reader) + grp_bytes + r1_inline;
            fidx_reader *r = (fidx_reader *)fx_buddy_alloc(sz);
            if (!r) return FIDX_NOMEM;
            memset(r, 0, sizeof(*r));
            r->file = f;
            r->col = col;
            r->striped = striped;
            r->cached_k[0] = UINT32_MAX;
            r->cached_k[1] = UINT32_MAX;
            uint8_t *tail = (uint8_t *)(r + 1);
            if (!is_glob && gc) {
                r->groups = (fx_group_view *)(void *)tail;
                tail = (uint8_t *)(r->groups + gc);
                if (striped) {
                    r->cached_g_fp_off[0]  = (uint64_t *)(void *)tail;
                    r->cached_g_fp_off[1]  = r->cached_g_fp_off[0] + gc;
                    r->cached_g_blk_off[0] = r->cached_g_fp_off[1] + gc;
                    r->cached_g_blk_off[1] = r->cached_g_blk_off[0] + gc;
                    tail += (size_t)gc * 4u * sizeof(uint64_t);
                }
            }
            if (pref_sz) {
                if (small_in_meta) {
                    /* Zero-copy! Already loaded in f->meta_buf by fidx_open()! */
                    r->r1_small = f->meta_buf + pref_off;
                } else if (!is_glob) {
                    if (pref_off < f->meta_size) {
                        /* Partial overlap: reuse already-loaded prefix from meta_buf, pread only tail! */
                        size_t have = (size_t)(f->meta_size - pref_off);
                        memcpy(tail, f->meta_buf + pref_off, have);
                        if (!pread_all(f->fd, tail + have, r1_inline - have, f->meta_size)) {
                            fx_buddy_free(r);
                            return FIDX_IO;
                        }
                    } else if (!pread_all(f->fd, tail, r1_inline, pref_off)) {
                        fx_buddy_free(r);
                        return FIDX_IO;
                    }
                    r->r1_small = tail;
                }
            }
            if (!is_glob && gc) {
                const uint8_t *cp = col->desc_ptr;
                uint64_t small_off = 0u; /* Relative to r->r1_small */
                uint64_t r2_off = col->r2_off;
                uint64_t bk_off = col->bk_off, bk_end = col->bk_off + col->bk_size;
                uint64_t bmp_off = col->bump_off, bmp_end = col->bump_off + col->bump_size;
                for (uint32_t g = 0; g < gc; ++g) {
                    uint32_t r1_nb = fx_u32(cp + 0), r1_sb = fx_u32(cp + 4);
                    uint32_t r2_nb = fx_u32(cp + 8), r2_seed = fx_u32(cp + 12);
                    cp += FX_GROUP_DESC;
                    uint8_t bb = (uint8_t)(r1_sb >> 24);
                    bool ex_pages = (r1_sb & FX_FLAG_EXACT_PAGES) != 0u;
                    bool has_bump = (r1_sb & FX_FLAG_HAS_BUMP) != 0u;
                    bool in_small = (!striped) || (r1_nb > 0u && r1_nb < FX_TINY_BLOCKS);
                    uint8_t dv_len = 0u;
                    if (ex_pages) {
                        if (bk_off >= bk_end || 1u + (uint64_t)f->meta_buf[bk_off] > bk_end - bk_off) {
                            fx_buddy_free(r); return FIDX_CORRUPT;
                        }
                        dv_len = f->meta_buf[bk_off];
                    }
                    uint16_t bcnt = 0u;
                    if (has_bump) {
                        if (bmp_end - bmp_off < 2u || 2u + (uint64_t)fx_u16(f->meta_buf + bmp_off) * 10u > bmp_end - bmp_off) {
                            fx_buddy_free(r); return FIDX_CORRUPT;
                        }
                        bcnt = fx_u16(f->meta_buf + bmp_off);
                    }
                    r->groups[g] = (fx_group_view){
                        .r1_off = in_small ? small_off : 0u,
                        .r2_off = r2_off,
                        .bucket_off = bk_off + 1u,
                        .bump_off = bmp_off + 2u,
                        .bump_count = bcnt,
                        .bucket_len = dv_len,
                        .r1 = {r1_nb, r1_sb & FX_SEED_MASK},
                        .r2 = {r2_nb, r2_seed},
                        .blk_bits = bb,
                        .exact_pages = ex_pages
                    };
                    if (in_small) small_off += fx_ribbon_bytes(r1_nb, fx_r1_bits(bb));
                    r2_off += fx_ribbon_bytes(r2_nb, fx_r2_bits(bb));
                    if (ex_pages) bk_off += 1u + (uint64_t)dv_len;
                    if (has_bump) bmp_off += 2u + (uint64_t)bcnt * 10u;
                }
            }
            *out = r;
            return FIDX_OK;
        }
        if (cmp < 0) lo = mid + 1u; else hi = mid;
    }
    return FIDX_MISMATCH;
}

void fidx_reader_close(fidx_reader *r)
{
    if (!r) return;
    fx_buddy_free(r->stripe_buf);
    fx_buddy_free(r->blk_buf);
    fx_buddy_free(r);
}

/* Compute and cache exact FP & BLK byte offsets for stripe k in O(group_count) (~25 ns, zero alloc). */
static inline uint32_t stripe_slot(const fidx_reader *rc, uint32_t k)
{
    fidx_reader *r = (fidx_reader *)(uintptr_t)rc;
    if (r->cached_k[0] == k) return 0u;
    if (r->cached_k[1] == k) return 1u;
    uint32_t slot = r->cache_next & 1u;
    r->cache_next ^= 1u;
    uint32_t gc = r->file->group_count;
    uint64_t s_off = 0, s_fp_len = 0, s_blk_len = 0;
    for (uint32_t g = 0; g < gc; ++g) {
        uint32_t nb = r->groups[g].r1.nblocks;
        if (nb < FX_TINY_BLOCKS) continue;
        uint32_t tblks = nb + 1u;
        uint8_t bb = r->groups[g].blk_bits;
        uint64_t fp_b = (uint64_t)fx_fp_bits(bb) * 8u;
        uint64_t bk_b = (uint64_t)bb * 8u;
        uint32_t s0 = fx_stripe_start(tblks, k);
        uint32_t s1 = fx_stripe_start(tblks, k + 1u);
        s_off += (uint64_t)s0 * (fp_b + bk_b);
        uint64_t cnt = (uint64_t)(s1 - s0);
        s_fp_len += cnt * fp_b;
        s_blk_len += cnt * bk_b;
    }
    uint64_t cur_fp = s_off;
    uint64_t cur_bk = s_off + s_fp_len;
    uint64_t *gf = r->cached_g_fp_off[slot];
    uint64_t *gb = r->cached_g_blk_off[slot];
    for (uint32_t g = 0; g < gc; ++g) {
        gf[g] = cur_fp;
        gb[g] = cur_bk;
        uint32_t nb = r->groups[g].r1.nblocks;
        if (nb < FX_TINY_BLOCKS) continue;
        uint32_t tblks = nb + 1u;
        uint32_t s0 = fx_stripe_start(tblks, k);
        uint32_t s1 = fx_stripe_start(tblks, k + 1u);
        if (s1 > s0) {
            uint8_t bb = r->groups[g].blk_bits;
            uint64_t cnt = (uint64_t)(s1 - s0);
            cur_fp += cnt * (uint64_t)fx_fp_bits(bb) * 8u;
            cur_bk += cnt * (uint64_t)bb * 8u;
        }
    }
    r->cached_k[slot] = k;
    r->cached_s_off[slot] = s_off;
    r->cached_s_fp_end[slot] = s_off + s_fp_len;
    r->cached_s_end[slot] = s_off + s_fp_len + s_blk_len;
    return slot;
}

static inline uint64_t stripe_byte_start(const fidx_reader *r, uint32_t k)
{
    if (k >= FX_STRIPES) return r->col->r1_stripe_size;
    return r->cached_s_off[stripe_slot(r, k)];
}

static inline uint64_t stripe_fp_end(const fidx_reader *r, uint32_t k)
{
    if (k >= FX_STRIPES) return r->col->r1_stripe_size;
    return r->cached_s_fp_end[stripe_slot(r, k)];
}

static inline uint64_t stripe_byte_end(const fidx_reader *r, uint32_t k)
{
    if (k >= FX_STRIPES) return r->col->r1_stripe_size;
    return r->cached_s_end[stripe_slot(r, k)];
}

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

/* Generic 128-bit Ribbon query for RIBBON2 (r_bits in 4..64) via 1 tiny pread (<=1.5 KiB). */
static inline uint64_t ribbon2_query(const fidx_file *f, uint64_t r2_off,
                                     const fx_ribbon_desc *d, uint32_t r_bits, uint64_t hash)
{
    uint32_t s;
    uint64_t clo, chi;
    fx_ribbon_row(hash, d->seed, d->nblocks, &s, &clo, &chi);
    uint32_t b = s >> 6;
    unsigned sh = s & 63u;
    unsigned rsh = 63u - sh;
    size_t step = (size_t)r_bits * 8u;
    uint8_t buf[3u * 64u * 8u];
    if (!pread_all(f->fd, buf, 3u * step, r2_off + (uint64_t)b * step)) return 0u;
    const uint8_t *b0 = buf, *b1 = buf + step, *b2 = buf + 2u * step;
    uint64_t out = 0;
    for (uint32_t j = 0; j < r_bits; ++j)
        out |= (ribbon_plane(b0, b1, b2, j, sh, rsh, clo, chi) << j);
    return out;
}

static inline uint64_t ribbon1_plane_rel_off(const fidx_reader *r, uint32_t group,
                                             uint32_t tblks, size_t unit_bytes, uint32_t b,
                                             bool is_blk)
{
    uint32_t k = fx_block_stripe(tblks, b);
    uint32_t slot = stripe_slot(r, k);
    uint32_t local_b = b - fx_stripe_start(tblks, k);
    const uint64_t *goff = is_blk ? r->cached_g_blk_off[slot] : r->cached_g_fp_off[slot];
    return goff[group] + (uint64_t)local_b * unit_bytes;
}

static inline const uint8_t *resolve_cached_unit(const fidx_reader *r, uint64_t off, size_t unit_bytes)
{
    if (r->stripe_buf && off >= r->win_off && off + unit_bytes <= r->win_off + r->win_len)
        return r->stripe_buf + (off - r->win_off);
    if (r->blk_buf && off >= r->blk_win_off && off + unit_bytes <= r->blk_win_off + r->blk_win_len)
        return r->blk_buf + (off - r->blk_win_off);
    return NULL;
}

static bool load_three_units(const fidx_reader *r, uint64_t o0, uint64_t o1, uint64_t o2,
                             size_t unit_bytes, uint8_t *tmp,
                             const uint8_t **p0, const uint8_t **p1, const uint8_t **p2)
{
    const uint8_t *c0 = resolve_cached_unit(r, o0, unit_bytes);
    const uint8_t *c1 = resolve_cached_unit(r, o1, unit_bytes);
    const uint8_t *c2 = resolve_cached_unit(r, o2, unit_bytes);
    if (c0 && c1 && c2) {
        *p0 = c0; *p1 = c1; *p2 = c2;
        return true;
    }
    if (!c0 && !c1 && !c2 && o1 == o0 + unit_bytes && o2 == o1 + unit_bytes) {
        if (!pread_all(r->file->fd, tmp, 3u * unit_bytes, r->col->r1_stripe_off + o0)) return false;
        *p0 = tmp; *p1 = tmp + unit_bytes; *p2 = tmp + 2u * unit_bytes;
        return true;
    }
    if (!c0) {
        if (!pread_all(r->file->fd, tmp, unit_bytes, r->col->r1_stripe_off + o0)) return false;
        c0 = tmp;
    }
    if (!c1) {
        if (!pread_all(r->file->fd, tmp + unit_bytes, unit_bytes, r->col->r1_stripe_off + o1)) return false;
        c1 = tmp + unit_bytes;
    }
    if (!c2) {
        if (!pread_all(r->file->fd, tmp + 2u * unit_bytes, unit_bytes, r->col->r1_stripe_off + o2)) return false;
        c2 = tmp + 2u * unit_bytes;
    }
    *p0 = c0; *p1 = c1; *p2 = c2;
    return true;
}

static inline bool bump_lookup(const fidx_reader *r, const fx_group_view *gv,
                               uint64_t hash, uint16_t *val_out)
{
    uint32_t lo = 0u, hi = gv->bump_count;
    const uint8_t *base = r->file->meta_buf + gv->bump_off;
    while (lo < hi) {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint64_t h = fx_u64(base + (size_t)mid * 10u);
        if (h == hash) {
            *val_out = fx_u16(base + (size_t)mid * 10u + 8u);
            return true;
        }
        if (h < hash) lo = mid + 1u; else hi = mid;
    }
    return false;
}

static inline uint64_t global_query_rg_mask(const fidx_reader *r, uint64_t hash)
{
    if (r->glob_cached && r->glob_hash == hash) return r->glob_mask;
    uint32_t gc = r->file->group_count;
    uint32_t fp_bits = fx_fp_bits(0u);
    uint32_t r_bits = fp_bits + gc;
    uint32_t s;
    uint64_t clo, chi;
    fx_ribbon_row(hash, r->col->global_desc.seed, r->col->global_desc.nblocks, &s, &clo, &chi);
    uint32_t b = s >> 6;
    unsigned sh = s & 63u;
    unsigned rsh = 63u - sh;
    size_t step = (size_t)r_bits * 8u;
    uint8_t stack_buf[3u * 64u * 8u];
    const uint8_t *b0;
    if (r->r1_small) {
        b0 = r->r1_small + (size_t)b * step;
    } else {
        uint64_t off = r->col->global_off + (uint64_t)b * step;
        size_t need = 3u * step;
        if (off + need <= r->file->meta_size) {
            b0 = r->file->meta_buf + off;
        } else if (off < r->file->meta_size) {
            size_t have = (size_t)(r->file->meta_size - off);
            memcpy(stack_buf, r->file->meta_buf + off, have);
            if (!pread_all(r->file->fd, stack_buf + have, need - have, r->file->meta_size))
                return (UINT64_C(1) << gc) - UINT64_C(1);
            b0 = stack_buf;
        } else {
            if (!pread_all(r->file->fd, stack_buf, need, off))
                return (UINT64_C(1) << gc) - UINT64_C(1);
            b0 = stack_buf;
        }
    }
    const uint8_t *b1 = b0 + step;
    const uint8_t *b2 = b1 + step;
    uint16_t want_fp = fx_fp(hash, fp_bits);
    /* Early-abort on high 4 fp planes before decoding rg_mask! */
    uint32_t hi4 = 0u;
    for (uint32_t k = 0u; k < 4u; ++k)
        hi4 |= (uint32_t)(ribbon_plane(b0, b1, b2, gc + fp_bits - 4u + k, sh, rsh, clo, chi) << k);
    uint64_t rg_mask = 0u;
    if (hi4 == ((uint32_t)want_fp >> (fp_bits - 4u))) {
        uint32_t lo_n = fp_bits - 4u;
        uint32_t lofp = 0u;
        for (uint32_t k = 0u; k < lo_n; ++k)
            lofp |= (uint32_t)(ribbon_plane(b0, b1, b2, gc + k, sh, rsh, clo, chi) << k);
        if (lofp == ((uint32_t)want_fp & ((1u << lo_n) - 1u))) {
            for (uint32_t g = 0u; g < gc; ++g)
                rg_mask |= (ribbon_plane(b0, b1, b2, g, sh, rsh, clo, chi) << g);
        }
    }
    fidx_reader *rw = (fidx_reader *)(uintptr_t)r;
    rw->glob_cached = true;
    rw->glob_hash = hash;
    rw->glob_mask = rg_mask;
    return rg_mask;
}

static uint64_t exact_buckets_to_mask63(const fidx_reader *r, uint32_t group, uint64_t bmask)
{
    const fx_group_view *gv = &r->groups[group];
    uint32_t rows = r->file->rows[group];
    uint32_t B = fx_num_buckets(gv->blk_bits);
    uint32_t ends[FIDX_BLOCKS];
    if (!fx_decode_buckets_dv(r->file->meta_buf + gv->bucket_off, gv->bucket_len, B, ends))
        return FX_ALL_BLOCKS;
    uint64_t m63 = 0;
    while (bmask) {
        uint32_t bk = (uint32_t)__builtin_ctzll(bmask);
        bmask &= bmask - 1u;
        if (bk >= B) continue;
        uint32_t s = bk ? ends[bk - 1u] : 0u;
        uint32_t e = ends[bk];
        if (s >= e || s >= rows) continue;
        if (e > rows) e = rows;
        uint32_t f0 = (uint32_t)(((uint64_t)s * FIDX_BLOCKS) / rows);
        uint32_t f1 = (uint32_t)(((uint64_t)(e - 1u) * FIDX_BLOCKS) / rows);
        uint32_t span = f1 - f0 + 1u;
        m63 |= (span >= FIDX_BLOCKS) ? FX_ALL_BLOCKS : (((UINT64_C(1) << span) - UINT64_C(1)) << f0);
    }
    return m63 & FX_ALL_BLOCKS;
}

/* Factorized early-abort 128-bit Ribbon probe with progressive FP/BLK split, BuRR bump, and Global Ribbon. */
static uint64_t probe_group_mask(const fidx_reader *r, uint32_t group, uint64_t hash,
                                 bool canonical63)
{
    if (r->col->is_global) {
        uint64_t rg_mask = global_query_rg_mask(r, hash);
        return ((rg_mask >> group) & UINT64_C(1)) ? FX_ALL_BLOCKS : 0u;
    }
    const fx_group_view *gv = &r->groups[group];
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

    bool tier1 = (!r->striped || gv->r1.nblocks < FX_TINY_BLOCKS);
    uint8_t tmp_fp[3u * 10u * 8u];
    const uint8_t *fp0, *fp1, *fp2;
    uint32_t fp_base = 0u;
    uint32_t tblks = gv->r1.nblocks + 1u;
    uint32_t k0 = 0, slot0 = 0, s0 = 0, s_end = 0;

    if (tier1) {
        /* Tier 1 (small col or tiny RG <256 blocks): contiguous full blocks in RAM (0 syscalls!). */
        size_t blk_bytes = (size_t)(fp_bits + bb) * 8u;
        fp0 = r->r1_small + gv->r1_off + (size_t)b * blk_bytes;
        fp1 = fp0 + blk_bytes;
        fp2 = fp1 + blk_bytes;
        fp_base = bb;
    } else {
        /* Tier 2: progressive bit-plane layout -> load ONLY FP planes first! */
        size_t fp_bytes = (size_t)fp_bits * 8u;
        k0 = fx_block_stripe(tblks, b);
        slot0 = stripe_slot(r, k0);
        s0 = fx_stripe_start(tblks, k0);
        s_end = fx_stripe_start(tblks, k0 + 1u);
        uint64_t o0 = r->cached_g_fp_off[slot0][group] + (uint64_t)(b - s0) * fp_bytes;
        uint64_t o1 = (b + 1u < s_end) ? (o0 + fp_bytes)
                                       : ribbon1_plane_rel_off(r, group, tblks, fp_bytes, b + 1u, false);
        uint64_t o2 = (b + 2u < s_end) ? (o1 + fp_bytes)
                                       : ribbon1_plane_rel_off(r, group, tblks, fp_bytes, b + 2u, false);
        if (!load_three_units(r, o0, o1, o2, fp_bytes, tmp_fp, &fp0, &fp1, &fp2))
            return FX_ALL_BLOCKS;
    }

    bool bumped_hit = false;
    uint32_t tag = 0u;
    /* Stage 1: top 4 fp planes (rejects 93.75% of misses in 4 POPCNTs). */
    uint32_t hi4 = 0;
    for (uint32_t k = 0; k < 4u; ++k)
        hi4 |= (uint32_t)(ribbon_plane(fp0, fp1, fp2, fp_base + fp_bits - 4u + k, sh, rsh, clo, chi) << k);
    bool fp_ok = (hi4 == ((uint32_t)want_fp >> (fp_bits - 4u)));
    if (fp_ok) {
        /* Stage 2: remaining fp planes (rejects 99.6%-99.8% before touching blk_bits). */
        uint32_t lo_n = fp_bits - 4u;
        uint32_t lofp = 0;
        for (uint32_t k = 0; k < lo_n; ++k)
            lofp |= (uint32_t)(ribbon_plane(fp0, fp1, fp2, fp_base + k, sh, rsh, clo, chi) << k);
        fp_ok = (lofp == ((uint32_t)want_fp & ((1u << lo_n) - 1u)));
    }
    /* Always check BUMP when bump_count > 0: even if RIBBON1 randomly matched want_fp (1/512),
     * the exact BUMP record MUST override RIBBON1's unsolved tag (100% zero false negatives!). */
    if (gv->bump_count) {
        uint16_t bval = 0u;
        if (bump_lookup(r, gv, hash, &bval)) {
            bumped_hit = true;
            tag = bb ? (uint32_t)(bval & ((1u << bb) - 1u)) : 0u;
        }
    }
    if (!fp_ok && !bumped_hit) return 0u;

    if (bb == 0u) return FX_ALL_BLOCKS;

    /* Stage 3: decode blk_bits tag (only executed on actual non-bumped hits!). */
    if (!bumped_hit) {
        const uint8_t *bk0 = fp0, *bk1 = fp1, *bk2 = fp2;
        uint8_t tmp_bk[3u * 6u * 8u];
        if (!tier1) {
            /* Lazy single adjacent pread of the stripe's BLK half on the first hit RG! */
            fidx_reader *rw = (fidx_reader *)(uintptr_t)r;
            if (rw->pending_blk_len > 0u && rw->blk_win_len == 0u) {
                size_t blen = rw->pending_blk_len;
                if (blen > rw->blk_buf_cap) {
                    uint8_t *nb = (uint8_t *)fx_buddy_realloc(rw->blk_buf, 0u, blen);
                    if (nb) { rw->blk_buf = nb; rw->blk_buf_cap = blen; }
                }
                if (rw->blk_buf && blen <= rw->blk_buf_cap &&
                    pread_all(rw->file->fd, rw->blk_buf, blen, rw->col->r1_stripe_off + rw->pending_blk_off)) {
                    rw->blk_win_off = rw->pending_blk_off;
                    rw->blk_win_len = blen;
                }
                rw->pending_blk_len = 0u;
            }
            size_t bk_bytes = (size_t)bb * 8u;
            uint32_t bslot0 = stripe_slot(r, k0);
            uint64_t bo0 = r->cached_g_blk_off[bslot0][group] + (uint64_t)(b - s0) * bk_bytes;
            uint64_t bo1 = (b + 1u < s_end) ? (bo0 + bk_bytes)
                                            : ribbon1_plane_rel_off(r, group, tblks, bk_bytes, b + 1u, true);
            uint64_t bo2 = (b + 2u < s_end) ? (bo1 + bk_bytes)
                                            : ribbon1_plane_rel_off(r, group, tblks, bk_bytes, b + 2u, true);
            if (!load_three_units(r, bo0, bo1, bo2, bk_bytes, tmp_bk, &bk0, &bk1, &bk2))
                return FX_ALL_BLOCKS;
        }
        for (uint32_t k = 0; k < bb; ++k)
            tag |= (uint32_t)(ribbon_plane(bk0, bk1, bk2, k, sh, rsh, clo, chi) << k);
    }

    uint32_t B = fx_num_buckets(bb);
    uint64_t all_B = (UINT64_C(1) << B) - UINT64_C(1);
    uint64_t bmask = 0;
    if (__builtin_expect(tag < B, 1)) {
        bmask = UINT64_C(1) << tag;
    } else {
        if (!gv->r2.nblocks) return 0u;
        uint64_t v = ribbon2_query(r->file, gv->r2_off, &gv->r2, fx_r2_bits(bb), hash);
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
    size_t order[FIDX_MAX_COLUMNS];
    size_t active_n = 0u;
    for (size_t i = 0; i < term_count; ++i) {
        const fidx_term *t = &terms[i];
        if (!t->index || (!t->key && t->key_size)) return FIDX_INVALID;
        if (source && memcmp(source, t->index->file->source, FIDX_SOURCE_BYTES) != 0)
            return FIDX_MISMATCH;
        source = t->index->file->source;
        if (group >= t->index->file->group_count || t->index->file->rows[group] != group_rows)
            return FIDX_MISMATCH;
        if (group_rows < FIDX_MIN_ROWS || !fx_supports(t->index->col->pipeline, t->predicate, t->key_size))
            continue;
        if (active_n < FIDX_MAX_COLUMNS) order[active_n++] = i;
    }

    /* Cardinality/cost-ordered evaluation: [GLOBAL 1-probe -> high-card -> low-card]. */
    for (size_t i = 1u; i < active_n; ++i) {
        size_t idx = order[i];
        const fx_col_meta *cm = terms[idx].index->col;
        size_t j = i;
        while (j > 0u) {
            const fx_col_meta *pm = terms[order[j - 1u]].index->col;
            bool better = (cm->is_global && !pm->is_global) ||
                          (cm->is_global == pm->is_global && cm->distinct_est > pm->distinct_est);
            if (!better) break;
            order[j] = order[j - 1u];
            --j;
        }
        order[j] = idx;
    }

    uint64_t acc = FX_ALL_BLOCKS;
    bool narrowed = false;
    for (size_t k = 0; k < active_n; ++k) {
        const fidx_term *t = &terms[order[k]];
        uint64_t hash = fx_hash(t->key, t->key_size, t->index->col->pipeline, t->index->col->seed);
        uint64_t m = probe_group_mask(t->index, group, hash, true);
        narrowed = true;
        acc &= m;
        if (!acc) { *out_mask = 0u; return FIDX_OK; }
    }

    if (!narrowed) return FIDX_UNAVAILABLE;
    *out_mask = acc;
    if (__builtin_popcountll(acc) > (int)(FIDX_BLOCKS / 2u)) return FIDX_UNAVAILABLE;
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

fidx_status fidx_probe_groups(const fidx_reader *rc, const fidx_prepared_key *key,
                              uint32_t first_group, uint32_t count, uint64_t *out_masks)
{
    if (!rc || !key || key->reader != rc || (count && !out_masks)) return FIDX_INVALID;
    if (first_group > rc->file->group_count || count > rc->file->group_count - first_group)
        return FIDX_MISMATCH;
    bool sup = fx_supports(rc->col->pipeline, key->predicate, key->size);
    if (!sup) {
        for (uint32_t i = 0; i < count; ++i) out_masks[i] = FX_ALL_BLOCKS;
        return FIDX_OK;
    }

    /* Fast path for cardinality-gated Global Ribbon (blk_bits==0): 1 single Ribbon probe
     * resolves ALL groups in ~20 ns (0 syscalls when inside 16 KiB fidx_open prefix)! */
    if (rc->col->is_global) {
        uint64_t rg_mask = global_query_rg_mask(rc, key->hash);
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t g = first_group + i;
            if (rc->file->rows[g] < FIDX_MIN_ROWS) out_masks[i] = FX_ALL_BLOCKS;
            else out_masks[i] = ((rg_mask >> g) & UINT64_C(1)) ? FX_ALL_BLOCKS : 0u;
        }
        return FIDX_OK;
    }

    /* Single-threaded progressive stripe load for striped columns (>256 KiB):
     * - Single-stripe (min_k == max_k): 1 pread of ONLY FP planes (-25% to -40% bytes on misses!),
     *   with adjacent BLK half lazily loaded ONLY if an RG hits (0 disk seek, 0 preads on miss!).
     * - Multi-stripe (min_k < max_k): 1 contiguous pread covering [min_k..max_k]. */
    fidx_reader *r = (fidx_reader *)(uintptr_t)rc;
    r->pending_blk_len = 0u;
    r->blk_win_len = 0u;
    if (count > 1u && r->striped) {
        uint64_t pos_mix = fx_mix64(key->hash);
        uint32_t min_k = FX_STRIPES, max_k = 0;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t g = first_group + i;
            const fx_group_view *gv = &r->groups[g];
            if (r->file->rows[g] < FIDX_MIN_ROWS || gv->r1.nblocks < FX_TINY_BLOCKS)
                continue;
            uint32_t s = fx_ribbon_start(pos_mix, gv->r1.nblocks);
            uint32_t tblks = gv->r1.nblocks + 1u;
            uint32_t b = s >> 6;
            uint32_t k0 = fx_block_stripe(tblks, b);
            uint32_t k1 = fx_block_stripe(tblks, b + 2u);
            if (k0 < min_k) min_k = k0;
            if (k1 > max_k) max_k = k1;
        }
        if (min_k <= max_k) {
            uint64_t w_off = stripe_byte_start(r, min_k);
            uint64_t w_end = stripe_fp_end(r, max_k);
            uint64_t full_end = stripe_byte_end(r, max_k);
            r->pending_blk_off = w_end;
            r->pending_blk_len = (size_t)(full_end - w_end);
            size_t w_len = (size_t)(w_end - w_off);
            if (w_len > 0u) {
                if (w_len > r->stripe_buf_cap) {
                    uint8_t *nb = (uint8_t *)fx_buddy_realloc(r->stripe_buf, 0u, w_len);
                    if (nb) { r->stripe_buf = nb; r->stripe_buf_cap = w_len; }
                }
                if (r->stripe_buf && w_len <= r->stripe_buf_cap &&
                    pread_all(r->file->fd, r->stripe_buf, w_len, r->col->r1_stripe_off + w_off)) {
                    r->win_off = w_off;
                    r->win_len = w_len;
                } else {
                    r->win_len = 0u;
                }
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
    uint32_t rows = r->file->rows[group];
    if (r->col->is_global || block_mask == FX_ALL_BLOCKS)
        return emit_uniform_ranges(rows, block_mask, emit, ctx);
    const fx_group_view *gv = &r->groups[group];
    if (!gv->exact_pages)
        return emit_uniform_ranges(rows, block_mask, emit, ctx);

    uint32_t B = fx_num_buckets(gv->blk_bits);
    uint32_t ends[FIDX_BLOCKS];
    if (!fx_decode_buckets_dv(r->file->meta_buf + gv->bucket_off, gv->bucket_len, B, ends))
        return emit_uniform_ranges(rows, FX_ALL_BLOCKS, emit, ctx);
    uint64_t m = block_mask & ((UINT64_C(1) << B) - UINT64_C(1));
    uint32_t emitted = 0;
    while (m) {
        uint32_t b0 = (uint32_t)__builtin_ctzll(m);
        uint32_t b1 = b0;
        while (b1 + 1u < B && ((m >> (b1 + 1u)) & 1u)) ++b1;
        uint32_t s0 = b0 ? ends[b0 - 1u] : 0u;
        uint32_t e1 = ends[b1];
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

/* ---- Directions 2 & 3: Cardinality-Ordered Multi-Column AND / IN + Exact Monotonic 2-Pointer Merge ---- */

typedef struct {
    uint32_t s;
    uint32_t e;
} fx_row_range;

struct fidx_eval_plan {
    const fidx_file *file;
    uint32_t group_count;
    uint32_t term_count;       /* Number of non-global narrowing terms stored in readers/masks */
    fidx_reader **readers;     /* [term_count], ordered by descending distinct_est */
    uint64_t *masks;           /* [term_count * group_count], native exact-page or 63-block masks */
    uint8_t *alive;            /* [group_count], 1 if RG survived all predicates */
};

static uint32_t mask_to_sorted_ranges(const fidx_reader *r, uint32_t group, uint64_t block_mask,
                                      fx_row_range out[FIDX_BLOCKS])
{
    uint32_t rows = r->file->rows[group];
    if (block_mask == FX_ALL_BLOCKS || r->col->is_global) {
        out[0] = (fx_row_range){0u, rows};
        return rows ? 1u : 0u;
    }
    const fx_group_view *gv = &r->groups[group];
    uint32_t n = 0u;
    if (gv->exact_pages) {
        uint32_t B = fx_num_buckets(gv->blk_bits);
        uint32_t ends[FIDX_BLOCKS];
        if (!fx_decode_buckets_dv(r->file->meta_buf + gv->bucket_off, gv->bucket_len, B, ends)) {
            out[0] = (fx_row_range){0u, rows};
            return rows ? 1u : 0u;
        }
        uint64_t m = block_mask & ((UINT64_C(1) << B) - UINT64_C(1));
        while (m) {
            uint32_t b0 = (uint32_t)__builtin_ctzll(m);
            uint32_t b1 = b0;
            while (b1 + 1u < B && ((m >> (b1 + 1u)) & 1u)) ++b1;
            uint32_t s0 = b0 ? ends[b0 - 1u] : 0u;
            uint32_t e1 = ends[b1];
            if (e1 > rows) e1 = rows;
            if (s0 < e1) out[n++] = (fx_row_range){s0, e1};
            uint64_t span = (b1 - b0 + 1u == 64u) ? UINT64_MAX : (((UINT64_C(1) << (b1 - b0 + 1u)) - 1u) << b0);
            m &= ~span;
        }
        return n;
    }
    uint64_t m = block_mask & FX_ALL_BLOCKS;
    while (m) {
        uint32_t b0 = (uint32_t)__builtin_ctzll(m);
        uint32_t b1 = b0;
        while (b1 + 1u < FIDX_BLOCKS && ((m >> (b1 + 1u)) & 1u)) ++b1;
        uint32_t s0, e0, s1, e1;
        fidx_block_row_range(rows, b0, &s0, &e0);
        fidx_block_row_range(rows, b1, &s1, &e1);
        if (s0 < e1) out[n++] = (fx_row_range){s0, e1};
        uint64_t span = (b1 - b0 + 1u == 64u) ? UINT64_MAX : (((UINT64_C(1) << (b1 - b0 + 1u)) - 1u) << b0);
        m &= ~span;
    }
    return n;
}

static uint32_t intersect_sorted_ranges(const fx_row_range *a, uint32_t na,
                                        const fx_row_range *b, uint32_t nb,
                                        fx_row_range *out)
{
    uint32_t i = 0u, j = 0u, n = 0u;
    while (i < na && j < nb) {
        uint32_t s = a[i].s > b[j].s ? a[i].s : b[j].s;
        uint32_t e = a[i].e < b[j].e ? a[i].e : b[j].e;
        if (s < e) out[n++] = (fx_row_range){s, e};
        if (a[i].e < b[j].e) ++i; else ++j;
    }
    return n;
}

/* Probe only alive groups of a single reader, minimizing Tier 2 window to surviving RG span. */
static void probe_alive_groups(const fidx_reader *rc, const fidx_prepared_key *key,
                               uint8_t *alive, uint64_t *out_masks)
{
    uint32_t gc = rc->file->group_count;
    if (rc->col->is_global) {
        uint64_t rg_mask = global_query_rg_mask(rc, key->hash);
        for (uint32_t g = 0u; g < gc; ++g) {
            if (!alive[g]) continue;
            if (rc->file->rows[g] < FIDX_MIN_ROWS) continue;
            if (!((rg_mask >> g) & UINT64_C(1))) alive[g] = 0u;
        }
        return;
    }
    fidx_reader *r = (fidx_reader *)(uintptr_t)rc;
    r->pending_blk_len = 0u;
    r->blk_win_len = 0u;
    if (r->striped) {
        uint64_t pos_mix = fx_mix64(key->hash);
        uint32_t min_k = FX_STRIPES, max_k = 0u;
        for (uint32_t g = 0u; g < gc; ++g) {
            if (!alive[g]) continue;
            const fx_group_view *gv = &r->groups[g];
            if (r->file->rows[g] < FIDX_MIN_ROWS || gv->r1.nblocks < FX_TINY_BLOCKS) continue;
            uint32_t s = fx_ribbon_start(pos_mix, gv->r1.nblocks);
            uint32_t tblks = gv->r1.nblocks + 1u;
            uint32_t b = s >> 6;
            uint32_t k0 = fx_block_stripe(tblks, b);
            uint32_t k1 = fx_block_stripe(tblks, b + 2u);
            if (k0 < min_k) min_k = k0;
            if (k1 > max_k) max_k = k1;
        }
        if (min_k <= max_k) {
            uint64_t w_off = stripe_byte_start(r, min_k);
            uint64_t w_end = stripe_fp_end(r, max_k);
            uint64_t full_end = stripe_byte_end(r, max_k);
            r->pending_blk_off = w_end;
            r->pending_blk_len = (size_t)(full_end - w_end);
            size_t w_len = (size_t)(w_end - w_off);
            if (w_len > 0u) {
                if (w_len > r->stripe_buf_cap) {
                    uint8_t *nb = (uint8_t *)fx_buddy_realloc(r->stripe_buf, 0u, w_len);
                    if (nb) { r->stripe_buf = nb; r->stripe_buf_cap = w_len; }
                }
                if (r->stripe_buf && w_len <= r->stripe_buf_cap &&
                    pread_all(r->file->fd, r->stripe_buf, w_len, r->col->r1_stripe_off + w_off)) {
                    r->win_off = w_off;
                    r->win_len = w_len;
                } else {
                    r->win_len = 0u;
                }
            }
        }
    }
    for (uint32_t g = 0u; g < gc; ++g) {
        if (!alive[g]) { out_masks[g] = 0u; continue; }
        if (r->file->rows[g] < FIDX_MIN_ROWS) { out_masks[g] = FX_ALL_BLOCKS; continue; }
        uint64_t m = probe_group_mask(r, g, key->hash, false);
        out_masks[g] = m;
        if (!m) alive[g] = 0u;
    }
}

fidx_status fidx_eval_and(const fidx_file *f,
                          const fidx_col_pred *preds, size_t pred_count,
                          fidx_eval_plan **out_plan,
                          uint32_t *out_surviving_groups)
{
    if (!out_plan) return FIDX_INVALID;
    *out_plan = NULL;
    if (out_surviving_groups) *out_surviving_groups = 0u;
    if (!f || (!preds && pred_count)) return FIDX_INVALID;

    uint32_t gc = f->group_count;
    typedef struct {
        size_t idx;
        const fx_col_meta *cm;
    } fx_pred_ref;

    fx_pred_ref order[FIDX_MAX_COLUMNS];
    size_t ord_n = 0u;
    size_t non_glob_n = 0u;
    for (size_t i = 0; i < pred_count; ++i) {
        if (!preds[i].column || (!preds[i].key && preds[i].key_size)) return FIDX_INVALID;
        const fx_col_meta *cm = find_col_meta(f, preds[i].column);
        if (!cm || !fx_supports(cm->pipeline, preds[i].predicate, preds[i].key_size)) continue;
        if (ord_n < FIDX_MAX_COLUMNS) {
            order[ord_n++] = (fx_pred_ref){i, cm};
            if (!cm->is_global) ++non_glob_n;
        }
    }

    /* Sort by optimal execution order: [GLOBAL 1-probe -> high-card -> low-card]. */
    for (size_t i = 1u; i < ord_n; ++i) {
        fx_pred_ref cur = order[i];
        size_t j = i;
        while (j > 0u) {
            const fx_col_meta *pm = order[j - 1u].cm;
            bool better = (cur.cm->is_global && !pm->is_global) ||
                          (cur.cm->is_global == pm->is_global && cur.cm->distinct_est > pm->distinct_est);
            if (!better) break;
            order[j] = order[j - 1u];
            --j;
        }
        order[j] = cur;
    }

    size_t rdr_bytes  = non_glob_n * sizeof(fidx_reader *);
    size_t mask_bytes = non_glob_n * (size_t)gc * sizeof(uint64_t);
    size_t alive_bytes = (size_t)gc;
    size_t total = sizeof(fidx_eval_plan) + rdr_bytes + mask_bytes + alive_bytes + 16u;
    fidx_eval_plan *p = (fidx_eval_plan *)fx_buddy_alloc(total);
    if (!p) return FIDX_NOMEM;
    memset(p, 0, sizeof(*p));
    p->file = f;
    p->group_count = gc;
    uint8_t *tail = (uint8_t *)(p + 1);
    if (non_glob_n) {
        p->readers = (fidx_reader **)(void *)tail;
        tail += rdr_bytes;
        p->masks = (uint64_t *)(void *)tail;
        tail += mask_bytes;
    }
    p->alive = tail;
    memset(p->alive, 1, alive_bytes);

    uint32_t alive_cnt = gc;
    for (size_t k = 0; k < ord_n && alive_cnt > 0u; ++k) {
        const fidx_col_pred *pr = &preds[order[k].idx];
        fidx_reader *rd = NULL;
        fidx_status st = fidx_column(f, pr->column, &rd);
        if (st != FIDX_OK) { fidx_eval_plan_close(p); return st; }
        fidx_prepared_key pk;
        fidx_key_prepare(rd, pr->predicate, pr->key, pr->key_size, &pk);
        if (order[k].cm->is_global) {
            probe_alive_groups(rd, &pk, p->alive, NULL);
            fidx_reader_close(rd);
        } else {
            uint32_t slot = p->term_count++;
            p->readers[slot] = rd;
            probe_alive_groups(rd, &pk, p->alive, p->masks + (size_t)slot * gc);
        }
        alive_cnt = 0u;
        for (uint32_t g = 0u; g < gc; ++g) alive_cnt += p->alive[g];
    }

    /* Final exact 2-pointer check when >=2 non-global terms survived in the same RG:
     * eliminates false RG survivors whose per-column page ranges do not actually overlap! */
    if (alive_cnt > 0u && p->term_count >= 2u) {
        alive_cnt = 0u;
        for (uint32_t g = 0u; g < gc; ++g) {
            if (!p->alive[g]) continue;
            fx_row_range a[FIDX_BLOCKS], b[FIDX_BLOCKS], tmp[FIDX_BLOCKS];
            uint32_t na = 1u;
            a[0] = (fx_row_range){0u, f->rows[g]};
            for (uint32_t t = 0u; t < p->term_count && na > 0u; ++t) {
                uint64_t m = p->masks[(size_t)t * gc + g];
                if (m == FX_ALL_BLOCKS) continue;
                uint32_t nb = mask_to_sorted_ranges(p->readers[t], g, m, b);
                na = intersect_sorted_ranges(a, na, b, nb, tmp);
                if (na) memcpy(a, tmp, (size_t)na * sizeof(*a));
            }
            if (!na) p->alive[g] = 0u;
            else ++alive_cnt;
        }
    }

    *out_plan = p;
    if (out_surviving_groups) *out_surviving_groups = alive_cnt;
    return FIDX_OK;
}

fidx_status fidx_eval_in(const fidx_file *f, const char *column, fidx_predicate predicate,
                         const void *const *keys, const size_t *key_sizes, size_t key_count,
                         fidx_eval_plan **out_plan,
                         uint32_t *out_surviving_groups)
{
    if (!out_plan) return FIDX_INVALID;
    *out_plan = NULL;
    if (out_surviving_groups) *out_surviving_groups = 0u;
    if (!f || !column || !*column || ((!keys || !key_sizes) && key_count)) return FIDX_INVALID;

    uint32_t gc = f->group_count;
    fidx_reader *rd = NULL;
    fidx_status st = fidx_column(f, column, &rd);
    if (st != FIDX_OK) return st;

    size_t rdr_bytes   = sizeof(fidx_reader *);
    size_t mask_bytes  = (size_t)gc * sizeof(uint64_t);
    size_t alive_bytes = (size_t)gc;
    fidx_eval_plan *p = (fidx_eval_plan *)fx_buddy_alloc(sizeof(fidx_eval_plan) + rdr_bytes + mask_bytes + alive_bytes + 16u);
    if (!p) { fidx_reader_close(rd); return FIDX_NOMEM; }
    memset(p, 0, sizeof(*p));
    p->file = f;
    p->group_count = gc;
    uint8_t *tail = (uint8_t *)(p + 1);
    p->readers = (fidx_reader **)(void *)tail; tail += rdr_bytes;
    p->masks   = (uint64_t *)(void *)tail;     tail += mask_bytes;
    p->alive   = tail;
    p->readers[0] = rd;
    p->term_count = 1u;
    memset(p->masks, 0, mask_bytes);
    memset(p->alive, 0, alive_bytes);

    if (key_count > 0u) {
        uint64_t *tmp_m = (uint64_t *)fx_buddy_alloc((size_t)(gc ? gc : 1u) * sizeof(uint64_t));
        if (!tmp_m) { fidx_eval_plan_close(p); return FIDX_NOMEM; }
        /* Sort keys by hash-derived proportional stripe for stripe-window cache locality! */
        size_t *kord = (size_t *)fx_buddy_alloc(key_count * sizeof(size_t));
        uint64_t *kmix = (uint64_t *)fx_buddy_alloc(key_count * sizeof(uint64_t));
        if (!kord || !kmix) {
            fx_buddy_free(tmp_m); fx_buddy_free(kord); fx_buddy_free(kmix);
            fidx_eval_plan_close(p); return FIDX_NOMEM;
        }
        for (size_t i = 0; i < key_count; ++i) {
            kord[i] = i;
            uint64_t h = fx_hash(keys[i], key_sizes[i], rd->col->pipeline, rd->col->seed);
            kmix[i] = fx_mix64(h);
        }
        for (size_t i = 1u; i < key_count; ++i) {
            size_t idx = kord[i];
            uint64_t mv = kmix[idx];
            size_t j = i;
            while (j > 0u && kmix[kord[j - 1u]] > mv) { kord[j] = kord[j - 1u]; --j; }
            kord[j] = idx;
        }

        uint32_t saturated = 0u;
        for (size_t i = 0; i < key_count && saturated < gc; ++i) {
            size_t ki = kord[i];
            fidx_prepared_key pk;
            fidx_key_prepare(rd, predicate, keys[ki], key_sizes[ki], &pk);
            fidx_probe_groups(rd, &pk, 0u, gc, tmp_m);
            saturated = 0u;
            for (uint32_t g = 0u; g < gc; ++g) {
                p->masks[g] |= tmp_m[g];
                if (p->masks[g]) p->alive[g] = 1u;
                if (p->masks[g] == FX_ALL_BLOCKS) ++saturated;
            }
        }
        fx_buddy_free(tmp_m);
        fx_buddy_free(kord);
        fx_buddy_free(kmix);
    }

    uint32_t alive_cnt = 0u;
    for (uint32_t g = 0u; g < gc; ++g) alive_cnt += p->alive[g];
    *out_plan = p;
    if (out_surviving_groups) *out_surviving_groups = alive_cnt;
    return FIDX_OK;
}

int fidx_eval_group_alive(const fidx_eval_plan *p, uint32_t group)
{
    if (!p || group >= p->group_count) return 0;
    return (int)p->alive[group];
}

uint32_t fidx_eval_emit_ranges(const fidx_eval_plan *p, uint32_t group,
                               fidx_range_emit_fn emit, void *ctx)
{
    if (!p || group >= p->group_count || !p->alive[group]) return 0u;
    uint32_t rows = p->file->rows[group];
    if (!rows) return 0u;

    fx_row_range cur[FIDX_BLOCKS], nxt[FIDX_BLOCKS], tmp[FIDX_BLOCKS];
    uint32_t cur_n = 1u;
    cur[0] = (fx_row_range){0u, rows};

    for (uint32_t t = 0u; t < p->term_count && cur_n > 0u; ++t) {
        uint64_t m = p->masks[(size_t)t * p->group_count + group];
        if (m == FX_ALL_BLOCKS) continue;
        uint32_t nxt_n = mask_to_sorted_ranges(p->readers[t], group, m, nxt);
        cur_n = intersect_sorted_ranges(cur, cur_n, nxt, nxt_n, tmp);
        if (cur_n) memcpy(cur, tmp, (size_t)cur_n * sizeof(*cur));
    }
    if (!cur_n) return 0u;

    /* Pushdown cutoff: if exact selected rows > 50% of RG, emit single full-RG range. */
    uint32_t sel_rows = 0u;
    for (uint32_t i = 0u; i < cur_n; ++i) sel_rows += (cur[i].e - cur[i].s);
    if (sel_rows > rows / 2u) {
        if (emit) emit(ctx, 0u, rows);
        return 1u;
    }

    uint32_t emitted = 0u;
    for (uint32_t i = 0u; i < cur_n; ++i) {
        ++emitted;
        if (emit && !emit(ctx, cur[i].s, cur[i].e)) break;
    }
    return emitted;
}

void fidx_eval_plan_close(fidx_eval_plan *p)
{
    if (!p) return;
    for (uint32_t t = 0u; t < p->term_count; ++t)
        fidx_reader_close(p->readers[t]);
    fx_buddy_free(p);
}
