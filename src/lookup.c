#include "v3.h"

#include <stdlib.h>
#include <string.h>
#if FX_X86_AVX2
#include <immintrin.h>
#endif

typedef struct {
    uint8_t *raw, *expanded;
    const uint8_t *bitmap, *rank, *offsets, *checkpoints, *posts, *end;
} fx_group;

typedef struct fx_cached {
    fx_group group;
    struct fx_cached *newer, *older;
    size_t bytes;
    uint32_t id;
} fx_cached;

/* A verified bitmap can reject absent slots after its posting payload leaves
 * the cache. The retained bitmaps use at most an eighth of the same budget. */
typedef struct fx_miss {
    struct fx_miss *previous, *next;
    uint32_t group;
    uint8_t bits[];
} fx_miss;

typedef struct {
    uint64_t start, filter;
    fx_cached *cached;
    fx_miss *miss;
    fx_slot_map map;
    uint32_t rows, size;
    fx3_layout tiered;
    bool corrupt;
} fx_entry;

struct fidx_reader {
    fx_storage *storage;
    uint8_t source[FIDX_SOURCE_BYTES];
    uint32_t groups, identity;
    uint64_t seed, member_start;
    fx_pipeline pipeline;
    fidx_hash hash;
    uint8_t version;
    uint16_t flags;
    fx_entry *directory;
    fx_cached *newest, *oldest;
    fx_miss *miss_head, *miss_tail;
    size_t cache_budget;
    uint64_t cache_bytes;
    size_t miss_bytes;
    fidx_reader_stats stats;
};

static uint64_t max_group_size(uint32_t rows)
{
    uint32_t slots = fx_slots(rows);
    return FX_GROUP_HEADER + FX_CRC + fx_bitmap_bytes(slots) +
           (uint64_t)rows * 15 + (uint64_t)fx_ceil(rows, FX_STRIDE) * 8;
}

static void unlink_cache(fidx_reader *r, fx_cached *c)
{
    if (c->newer) c->newer->older = c->older;
    else r->newest = c->older;
    if (c->older) c->older->newer = c->newer;
    else r->oldest = c->newer;
}

static void remember(fidx_reader *r, fx_cached *c)
{
    c->newer = NULL;
    c->older = r->newest;
    if (r->newest) r->newest->newer = c;
    else r->oldest = c;
    r->newest = c;
}

static void discard(fidx_reader *r, fx_cached *c)
{
    unlink_cache(r, c);
    r->cache_bytes -= c->bytes;
    r->directory[c->id].cached = NULL;
    free(c->group.raw);
    free(c->group.expanded);
    free(c);
}

static size_t miss_size(const fx_entry *entry)
{
    return sizeof(fx_miss) + fx_slots(entry->rows) / 8;
}

static void drop_miss(fidx_reader *r, fx_miss *miss)
{
    fx_entry *entry = &r->directory[miss->group];
    if (miss->previous) miss->previous->next = miss->next;
    else r->miss_head = miss->next;
    if (miss->next) miss->next->previous = miss->previous;
    else r->miss_tail = miss->previous;
    r->miss_bytes -= miss_size(entry);
    entry->miss = NULL;
    free(miss);
}

static void retain_miss(fidx_reader *r, const fx_cached *c, size_t limit)
{
    fx_entry *entry = &r->directory[c->id];
    size_t size = miss_size(entry);
    if (entry->miss || size > limit) return;
    fx_miss *miss = malloc(size);
    if (!miss) return; /* The cache is optional. */
    while (r->miss_bytes > limit - size) drop_miss(r, r->miss_head);
    miss->group = c->id;
    miss->previous = r->miss_tail;
    miss->next = NULL;
    memcpy(miss->bits, c->group.bitmap, fx_slots(entry->rows) / 8);
    if (r->miss_tail) r->miss_tail->next = miss;
    else r->miss_head = miss;
    r->miss_tail = miss;
    entry->miss = miss;
    r->miss_bytes += size;
}

void fidx_reader_set_cache_bytes(fidx_reader *r, size_t bytes)
{
    if (!r) return;
    r->cache_budget = bytes;
    if (r->newest && r->newest->bytes > bytes) {
        while (r->miss_head) drop_miss(r, r->miss_head);
        while (r->oldest != r->newest) discard(r, r->oldest);
        return;
    }
    size_t miss_limit = bytes / 8;
    while (r->miss_bytes > miss_limit)
        drop_miss(r, r->miss_head);
    while (r->oldest != r->newest && r->cache_bytes > bytes - r->miss_bytes) {
        retain_miss(r, r->oldest, miss_limit);
        discard(r, r->oldest);
    }
    /* The remaining full group always wins over a retained bitmap. */
    while (r->miss_head && r->cache_bytes > bytes - r->miss_bytes)
        drop_miss(r, r->miss_head);
}

void fidx_reader_close(fidx_reader *r)
{
    if (!r) return;
    while (r->oldest) discard(r, r->oldest);
    while (r->miss_head) drop_miss(r, r->miss_head);
    free(r->directory);
    fx_storage_release(r->storage);
    free(r);
}

fidx_reader_stats fidx_reader_io_stats(const fidx_reader *r)
{
    return r ? r->stats : (fidx_reader_stats){0};
}

static fidx_status parse_header(fidx_reader *r, const uint8_t *prefix, uint64_t file_size,
                                const uint8_t source[FIDX_SOURCE_BYTES], const char *column)
{
    const uint32_t size = fx_u32(prefix + 8), column_len = fx_u32(prefix + 68);
    r->groups = fx_u32(prefix + 20);
    r->version = prefix[4];
    r->flags = (uint16_t)((unsigned)prefix[6] | (unsigned)prefix[7] << 8);
    bool tiered = fx_tiered(r->version);
    size_t (*header_size)(uint32_t, size_t, size_t) = tiered ? fx3_header_size : fx_header_size;
    if (memcmp(prefix, "FIDX", 4) ||
        !((r->version == FX_V1 && prefix[25] == FX_REP_RAW) ||
          (r->version == FX_V2 && prefix[25] == FX_REP_TAGGED) ||
          (tiered && prefix[25] == FX_REP_TIERED)) ||
        prefix[5] || (r->version == FX_V6 ? (r->flags & ~FX_LAYOUT_FLAGS) : r->flags) ||
        !fx_valid_hash(prefix[24]) ||
        (!tiered && prefix[24] == FIDX_HASH_XXH3_64) ||
        prefix[26] || prefix[27] ||
        fx_u64(prefix + 12) != file_size || r->groups > FIDX_MAX_GROUPS ||
        !column_len || column_len > FX_COLUMN_MAX || size > file_size ||
        size < header_size(r->groups, column_len, 1) ||
        size > header_size(r->groups, column_len, FX_PIPE_MAX)) return FIDX_CORRUPT;
    r->stats.bytes_read += size;
    const uint8_t *header = fx_view(r->storage, r->member_start, size);
    uint8_t *owned = NULL;
    if (!header) {
        owned = malloc(size);
        if (!owned) return FIDX_NOMEM;
        fidx_status status = fx_copy(r->storage, r->member_start, size, owned);
        if (status != FIDX_OK) {
            free(owned);
            return status;
        }
        header = owned;
    }
    fidx_status status = FIDX_CORRUPT;
    const uint8_t *end = header + size - FX_CRC;
    if (memcmp(prefix, header, FX_HEADER) ||
        (fx_sealed(r->version) ? fx_u32(end) != 0 : fx_crc(header, size - FX_CRC) != fx_u32(end)))
        goto done;
    const uint8_t *name = header + FX_HEADER;
    const uint32_t pipe_len = fx_u32(name + column_len);
    if (memchr(name, 0, column_len) || !pipe_len || pipe_len > FX_PIPE_MAX ||
        size != header_size(r->groups, column_len, pipe_len)) goto done;
    const uint8_t *pipeline = name + column_len + 4;
    char text[FX_PIPE_MAX + 1];
    if (memchr(pipeline, 0, pipe_len)) goto done;
    memcpy(text, pipeline, pipe_len);
    text[pipe_len] = 0;
    if (!fx_parse(text, &r->pipeline)) goto done;
    if (strlen(column) != column_len || memcmp(name, column, column_len) ||
        memcmp(header + 36, source, FIDX_SOURCE_BYTES)) {
        status = FIDX_MISMATCH;
        goto done;
    }
    memcpy(r->source, source, FIDX_SOURCE_BYTES);
    r->seed = fx_u64(header + 28);
    r->hash = (fidx_hash)header[24];
    r->identity = fx_version_identity(fx_identity(source, column, text, r->hash, r->seed),
                                      r->version);
    if (r->groups) {
        r->directory = malloc((size_t)r->groups * sizeof(*r->directory));
        if (!r->directory) {
            status = FIDX_NOMEM;
            goto done;
        }
    }
    const uint8_t *counts = pipeline + pipe_len, *p = counts;
    uint64_t start = size;
    if (tiered) {
        for (uint32_t g = 0; g < r->groups; ++g, p += FX3_ENTRY) {
            uint32_t rows = fx_u32(p);
            fx3_layout l = {fx_u32(p + 4), fx_u32(p + 8), fx_u32(p + 12)};
            if (rows > FIDX_MAX_ROWS || !fx3_valid_layout(l, rows, r->version)) goto done;
            uint64_t length = fx_tier_size_ex(r->version, r->flags, FX_DIRECTORY, l.buckets) +
                              (uint64_t)l.pages * FX3_PAGE;
            if (length > file_size - start) goto done;
            r->directory[g] = (fx_entry){.start = r->member_start + start,
                                         .rows = rows, .tiered = l};
            start += length;
        }
        for (uint32_t g = 0; g < r->groups; ++g) {
            fx_entry *entry = &r->directory[g];
            uint64_t length = fx_tier_size_ex(r->version, r->flags, FX_FILTER, entry->tiered.filters);
            if (length > file_size - start) goto done;
            entry->filter = r->member_start + start;
            start += length;
        }
    } else {
        p += (size_t)r->groups * 4;
        for (uint32_t g = 0; g < r->groups; ++g) {
            uint32_t rows = fx_u32(counts + (size_t)g * 4), length;
            if (rows > FIDX_MAX_ROWS || !fx_getvar(&p, end, &length) ||
                (rows < FIDX_MIN_ROWS ? length != 0 :
                 (length < FX_GROUP_HEADER + FX_CRC || length > max_group_size(rows))) ||
                length > file_size - start) goto done;
            r->directory[g] = (fx_entry){.start = r->member_start + start, .rows = rows,
                                         .size = length, .map = fx_slot_map_for(rows)};
            start += length;
        }
    }
    if (start != file_size) goto done;
    while (p < end)
        if (*p++ != 0) goto done;
    status = FIDX_OK;
done:
    free(owned);
    return status;
}

fidx_status fx_reader_open(fidx_reader **out, fx_storage *storage, uint64_t at, uint64_t size,
                           const uint8_t *source, const char *column, uint64_t bytes, bool sealed)
{
    uint8_t prefix[FX_HEADER];
    fidx_status status = fx_copy(storage, at, sizeof(prefix), prefix);
    if (status != FIDX_OK) return status;
    if (fx_sealed(prefix[4]) != sealed) return FIDX_CORRUPT;
    fidx_reader *r = calloc(1, sizeof(*r));
    if (!r) return FIDX_NOMEM;
    fx_storage_retain(storage);
    r->storage = storage;
    r->member_start = at;
    r->stats.bytes_read = bytes + sizeof(prefix);
    status = parse_header(r, prefix, size, source, column);
    if (status != FIDX_OK) {
        fidx_reader_close(r);
        return status;
    }
    r->cache_budget = FIDX_DEFAULT_CACHE_BYTES;
    *out = r;
    return FIDX_OK;
}

/* The catalog was bounds-checked by block.c. No nested or synthetic header is
 * needed: initialize a column directly from its shared rows and layouts. */
fidx_status fx_reader_shared(fidx_reader **out, fx_storage *storage, const uint8_t *source,
                             const char *column, const uint8_t *record, const uint8_t *rows,
                             uint32_t groups, uint64_t bytes)
{
    fidx_reader *r = calloc(1, sizeof(*r));
    if (!r) return FIDX_NOMEM;
    fx_storage_retain(storage);
    r->storage = storage;
    r->version = FX_V6;
    r->flags = (uint16_t)((unsigned)record[28] | (unsigned)record[29] << 8);
    r->groups = groups;
    r->seed = fx_u64(record + 16);
    r->hash = (fidx_hash)record[27];
    memcpy(r->source, source, FIDX_SOURCE_BYTES);
    size_t name = (size_t)record[24] | (size_t)record[25] << 8, pipe = record[26];
    char text[FX_PIPE_MAX + 1];
    memcpy(text, record + FX_SHARED_COLUMN + name, pipe);
    text[pipe] = 0;
    if (!fx_parse(text, &r->pipeline)) {
        fidx_reader_close(r);
        return FIDX_CORRUPT;
    }
    r->identity = fx_version_identity(fx_identity(source, column, text, r->hash, r->seed), FX_V6);
    r->stats.bytes_read = bytes;
    r->directory = groups ? calloc(groups, sizeof(*r->directory)) : NULL;
    if (groups && !r->directory) {
        fidx_reader_close(r);
        return FIDX_NOMEM;
    }
    const uint8_t *layout = record + FX_SHARED_COLUMN + name + pipe;
    uint64_t next = fx_u64(record);
    for (uint32_t g = 0; g < groups; ++g, layout += FX_SHARED_LAYOUT) {
        fx3_layout l = {fx_u32(layout), fx_u32(layout + 4), fx_u32(layout + 8)};
        r->directory[g] = (fx_entry){.start = next, .rows = fx_u32(rows + (size_t)g * 4), .tiered = l};
        next += fx_tier_size_ex(FX_V6, r->flags, FX_DIRECTORY, l.buckets) + (uint64_t)l.pages * FX3_PAGE;
    }
    for (uint32_t g = 0; g < groups; ++g) {
        fx_entry *e = &r->directory[g];
        e->filter = next;
        next += fx_tier_size_ex(FX_V6, r->flags, FX_FILTER, e->tiered.filters);
    }
    r->cache_budget = FIDX_DEFAULT_CACHE_BYTES;
    *out = r;
    return FIDX_OK;
}

fidx_status fidx_reader_open(fidx_reader **out, const char *path,
                            const uint8_t source[FIDX_SOURCE_BYTES], const char *column)
{
    return fidx_reader_open_ex(out, path, source, column, FIDX_OPEN_FAST);
}

fidx_status fidx_reader_open_ex(fidx_reader **out, const char *path,
                               const uint8_t *source, const char *column, fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !source || !column || !*column ||
        (flags != FIDX_OPEN_FAST && flags != FIDX_OPEN_VERIFY)) return FIDX_INVALID;
    fx_storage *storage;
    fidx_status status = fx_storage_open(&storage, path);
    if (status != FIDX_OK) return status;
    if (flags == FIDX_OPEN_VERIFY) status = fx_storage_verify(storage);
    uint8_t magic[8];
    if (status == FIDX_OK) status = fx_copy(storage, 0, sizeof(magic), magic);
    if (status == FIDX_OK && (!memcmp(magic, "FIDB", 4) ||
        (!memcmp(magic, "FIDX", 4) && fx_u32(magic + 4) == FX_BLOCK_FIDX))) {
        fidx_block *block = NULL;
        uint64_t bytes = sizeof(magic);
        status = fx_block_open(&block, storage, source, &bytes);
        if (status == FIDX_OK) status = fx_block_column(block, column, out, bytes);
        fidx_block_close(block);
    } else if (status == FIDX_OK) {
        uint64_t extent = fx_storage_size(storage) - (fx_sealed(magic[4]) ? FX_CRC : 0);
        status = fx_reader_open(out, storage, 0, extent,
                                source, column, sizeof(magic), fx_sealed(magic[4]));
    }
    fx_storage_release(storage);
    return status;
}

static bool validate_postings(const fx_group *g, uint32_t rows, uint32_t occupied)
{
    const uint8_t *off = g->offsets, *post = g->posts, *checkpoint = g->checkpoints;
    uint32_t position = 0, remaining = rows;
    for (uint32_t i = 0; i < occupied; ++i) {
        uint32_t delta, count;
        if (!fx_getvar(&off, g->checkpoints, &delta) ||
            delta > UINT32_MAX - position) return false;
        position += delta;
        if (position != (size_t)(post - g->posts)) return false;
        if (i % FX_STRIDE == 0) {
            if (fx_u32(checkpoint) != (size_t)(off - g->offsets) ||
                fx_u32(checkpoint + 4) != position) return false;
            checkpoint += 8;
        }
        if (!fx_getvar(&post, g->end, &count) || !count || count > remaining) return false;
        remaining -= count;
        if (fx_omit(count, rows)) continue;
        uint32_t row = 0;
        for (uint32_t j = 0; j < count; ++j) {
            if (!fx_getvar(&post, g->end, &delta) || (j && !delta) || delta >= rows - row)
                return false;
            row += delta;
        }
    }
    return off == g->checkpoints && checkpoint == g->posts && post == g->end;
}

static fidx_status read_group(fidx_reader *r, uint32_t group, fx_group *g)
{
    fx_entry entry = r->directory[group];
    uint8_t *p = malloc(entry.size);
    if (!p) return FIDX_NOMEM;
    g->raw = p;
    r->stats.bytes_read += entry.size;
    ++r->stats.group_reads;
    fidx_status status = fx_copy(r->storage, entry.start, entry.size, p);
    if (status != FIDX_OK) return status;
    uint32_t slots = fx_slots(entry.rows), occupied = fx_u32(p);
    uint32_t offsets = fx_u32(p + 4), posts = fx_u32(p + 8), tag = FX_GROUP_RAW;
    uint32_t ordinal_word = fx_u32(p + 12);
    if (r->version == FX_V2) {
        tag = ordinal_word >> FX_GROUP_TAG_SHIFT;
        ordinal_word &= FX_GROUP_ORDINAL;
    }
    uint64_t sections = FX_GROUP_HEADER + FX_CRC + (uint64_t)offsets +
                        (uint64_t)fx_ceil(occupied, FX_STRIDE) * 8 + posts;
    size_t raw_size = fx_bitmap_bytes(slots);
    if (ordinal_word != group || occupied > entry.rows || occupied > slots ||
        sections > entry.size || tag > FX_GROUP_ROARING) return FIDX_CORRUPT;
    size_t occupancy = entry.size - (size_t)sections;
    if ((tag == FX_GROUP_RAW ? occupancy != raw_size : occupancy >= raw_size) ||
        fx_crc_extend(r->identity, p, entry.size - FX_CRC) != fx_u32(p + entry.size - FX_CRC))
        return FIDX_CORRUPT;
    const uint8_t *stored = p + FX_GROUP_HEADER;
    if (tag == FX_GROUP_ROARING) {
        g->expanded = calloc(1, raw_size);
        if (!g->expanded) return FIDX_NOMEM;
        if (!fx_roar_decode(stored, occupancy, slots, occupied, g->expanded))
            return FIDX_CORRUPT;
    }
    g->bitmap = g->expanded ? g->expanded : stored;
    g->rank = g->bitmap + slots / 8;
    g->offsets = stored + occupancy;
    g->checkpoints = g->offsets + offsets;
    g->posts = g->checkpoints + (size_t)fx_ceil(occupied, FX_STRIDE) * 8;
    g->end = g->posts + posts;
    uint32_t ordinal = 0;
    for (uint32_t base = 0; base < slots; base += FX_RANK) {
        size_t at = (size_t)(base / FX_RANK) * 4;
        if (g->expanded) fx_put32(g->expanded + slots / 8 + at, ordinal);
        else if (fx_u32(g->rank + at) != ordinal) return FIDX_CORRUPT;
        uint32_t end = slots - base < FX_RANK ? slots : base + FX_RANK;
        ordinal += fx_pop(g->bitmap, base, end);
    }
    return ordinal == occupied && validate_postings(g, entry.rows, occupied) ? FIDX_OK : FIDX_CORRUPT;
}

static fidx_status cached_group(fidx_reader *r, uint32_t group, const fx_group **out)
{
    fx_entry *entry = &r->directory[group];
    if (entry->corrupt) return FIDX_CORRUPT;
    fx_cached *c = entry->cached;
    if (c) {
        if (c != r->newest) {
            unlink_cache(r, c);
            remember(r, c);
        }
    } else {
        c = calloc(1, sizeof(*c));
        if (!c) return FIDX_NOMEM;
        fidx_status status = read_group(r, group, &c->group);
        if (status != FIDX_OK) {
            entry->corrupt = status == FIDX_CORRUPT;
            if (entry->corrupt && entry->miss) drop_miss(r, entry->miss);
            free(c->group.raw);
            free(c->group.expanded);
            free(c);
            return status;
        }
        c->id = group;
        if (entry->miss) drop_miss(r, entry->miss);
        entry->cached = c;
        remember(r, c);
        c->bytes = sizeof(*c) + entry->size;
        if (c->group.expanded) c->bytes += fx_bitmap_bytes(fx_slots(entry->rows));
        r->cache_bytes += c->bytes;
        fidx_reader_set_cache_bytes(r, r->cache_budget);
    }
    *out = &c->group;
    return FIDX_OK;
}

void fidx_rows_free(fidx_rows *rows)
{
    if (!rows) return;
    free(rows->rows);
    *rows = (fidx_rows){0};
}

typedef struct {
    const uint8_t *cursor, *end;
    uint32_t count;
    fidx_reader *reader;
    uint32_t group, ref;
} fx_posting;

/* Read and validate the smallest independently protected unit. */
static fidx_status checked_unit(fidx_reader *r, uint32_t group, uint32_t unit,
                                uint64_t start, uint8_t *fallback, size_t n,
                                const uint8_t **out)
{
    r->stats.bytes_read += n;
    fidx_status status = fx_access(r->storage, start + unit * (uint64_t)n, n, fallback, out);
    if (status != FIDX_OK || fx_sealed(r->version)) return status;
    return fx3_unit_crc(r->identity, group, unit, *out, n) == fx_u32(*out + n - FX_CRC) ?
           FIDX_OK : FIDX_CORRUPT;
}

typedef struct {
    uint8_t fallback[FX3_PAGE];
    const uint8_t *bytes;
    uint32_t index;
} fx3_page;

static fidx_status get_frame(fidx_reader *r, uint32_t group, uint32_t ref,
                             fx3_page *page, fx3_frame *frame)
{
    const fx_entry *e = &r->directory[group];
    uint32_t index = ref / FX3_PAGE;
    if (index >= e->tiered.pages) return FIDX_CORRUPT;
    if (page->index != index) {
        uint64_t start = e->start + fx_tier_size_ex(r->version, r->flags, FX_DIRECTORY, e->tiered.buckets);
        ++r->stats.group_reads;
        fidx_status s = checked_unit(r, group, index, start, page->fallback, FX3_PAGE, &page->bytes);
        if (s != FIDX_OK) return s;
        page->index = index;
    }
    return fx3_parse_frame(page->bytes, ref % FX3_PAGE, e->rows, ref, frame) ?
           FIDX_OK : FIDX_CORRUPT;
}

static fidx_status checked_tier(fidx_reader *r, uint32_t group, fx_tier tier,
                                uint64_t start, fx_unit unit, uint8_t *fallback,
                                const uint8_t **bytes)
{
    if (!*bytes) {
        fidx_status s = fx_access(r->storage, start + unit.offset, unit.size, fallback, bytes);
        if (s != FIDX_OK) return s;
    }
    r->stats.bytes_read += unit.size;
    return fx_tier_crc(r->version, tier, r->identity, group, unit.index, *bytes, unit.size) ==
           fx_u32(*bytes + unit.size - FX_CRC) ? FIDX_OK : FIDX_CORRUPT;
}

static fidx_status read_record(fidx_reader *r, uint64_t start, fx_unit unit,
                               size_t width, uint8_t *fallback, const uint8_t **bytes)
{
    r->stats.bytes_read += width;
    return *bytes ? FIDX_OK :
           fx_access(r->storage, start + unit.offset + unit.record, width, fallback, bytes);
}

static fidx_status probe_v3(fidx_reader *r, uint32_t group, uint64_t hash,
                             const uint8_t *filter, fx_posting *post)
{
    const fx_entry *e = &r->directory[group];
    fx3_layout l = e->tiered;
    if (!l.filters) return FIDX_OK; /* An indexed, all-null group. */
    uint8_t fallback[FX3_PAGE];
    const uint8_t *bytes = filter;
    uint32_t block = fx3_filter_index(hash, l.filters);
    fx_unit unit = fx_tier_unit_ex(r->version, r->flags, FX_FILTER, l.filters, block);
    bool fast = fx_sealed(r->version);
    fidx_status s = fast ? read_record(r, e->filter, unit, FX4_FILTER, fallback, &bytes) :
                    checked_tier(r, group, FX_FILTER, e->filter, unit, fallback, &bytes);
    if (s != FIDX_OK) return s;
    if (!fx3_filter_test(bytes + (fast ? 0 : unit.record), hash)) return FIDX_OK;
    uint32_t bucket = fx3_bucket_index(hash, l.buckets), ref = 0;
    const uint8_t *page_bytes = NULL;
    uint32_t page_index = UINT32_MAX;
    for (uint32_t n = 0;; ++n, bucket = (bucket + 1) & (l.buckets - 1)) {
        if (n == l.buckets) return FIDX_CORRUPT;
        unit = fx_tier_unit_ex(r->version, r->flags, FX_DIRECTORY, l.buckets, bucket);
        if (fast) {
            bytes = NULL;
            s = read_record(r, e->start, unit, FX4_BUCKET, fallback, &bytes);
            if (s != FIDX_OK) return s;
        } else if (page_index != unit.index) {
            page_bytes = NULL;
            s = checked_tier(r, group, FX_DIRECTORY, e->start, unit, fallback, &page_bytes);
            if (s != FIDX_OK) return s;
            page_index = unit.index;
        }
        if (!fast) bytes = page_bytes + unit.record;
        unsigned matches = fx3_matches(bytes, fx3_fingerprint(hash));
        bool full = true;
        for (unsigned slot = 0; slot < FX3_SLOTS; ++slot) {
            uint32_t value = fx_u32(bytes + 2 * FX3_SLOTS + 4 * slot);
            if (!value) {
                full = false;
            } else if (matches & (1u << (2 * slot))) {
                if (ref) return FIDX_UNAVAILABLE; /* Never choose between colliding fingerprints. */
                ref = value;
            }
        }
        if (!full) break;
    }
    if (!ref) return FIDX_OK;
    if (ref & FX3_INLINE) {
        if ((ref & ~FX3_INLINE) >= e->rows) return FIDX_CORRUPT;
        *post = (fx_posting){.count = 1, .reader = r, .group = group, .ref = ref};
    } else {
        fx3_page page;
        page.index = UINT32_MAX;
        fx3_frame frame;
        s = get_frame(r, group, ref, &page, &frame);
        if (s != FIDX_OK) return s;
        if (frame.remaining < 2 || frame.base) return FIDX_CORRUPT;
        *post = (fx_posting){.count = frame.remaining, .reader = r, .group = group, .ref = ref};
    }
    return FIDX_OK;
}

static fidx_status probe_hash(fidx_reader *r, uint32_t group, uint32_t rows,
                              const fidx_prepared_key *key, const uint8_t *filter, fx_posting *post)
{
    *post = (fx_posting){0};
    if (group >= r->groups || r->directory[group].rows != rows) return FIDX_MISMATCH;
    if (rows < FIDX_MIN_ROWS || !fx_supports(r->pipeline, key->predicate, key->size))
        return FIDX_UNAVAILABLE;
    const fx_entry *entry = &r->directory[group];
    if (entry->corrupt) return FIDX_CORRUPT;
    uint64_t hash = key->hash;
    if (fx_tiered(r->version)) return probe_v3(r, group, hash, filter, post);
    uint32_t slot = fx_slot(hash, entry->map);
    unsigned bit = 1u << (slot % 8);
    if (!entry->cached && entry->miss && !(entry->miss->bits[slot / 8] & bit))
        return FIDX_OK;
    const fx_group *g = NULL;
    fidx_status status = cached_group(r, group, &g);
    if (status != FIDX_OK) return status;
    if (!(g->bitmap[slot / 8] & bit)) return FIDX_OK;
    uint32_t rank_block = slot / FX_RANK;
    uint32_t ordinal = fx_u32(g->rank + (size_t)rank_block * 4) +
                       fx_pop(g->bitmap, rank_block * FX_RANK, slot);
    uint32_t block = ordinal / FX_STRIDE, delta;
    const uint8_t *checkpoint = g->checkpoints + (size_t)block * 8;
    const uint8_t *offset = g->offsets + fx_u32(checkpoint);
    uint32_t position = fx_u32(checkpoint + 4);
    for (uint32_t j = block * FX_STRIDE; j < ordinal; ++j) {
        if (!fx_getvar(&offset, g->checkpoints, &delta)) return FIDX_CORRUPT;
        position += delta;
    }
    const uint8_t *p = g->posts + position;
    uint32_t count;
    if (!fx_getvar(&p, g->end, &count)) return FIDX_CORRUPT;
    *post = (fx_posting){.cursor = p, .end = g->end, .count = count};
    return fx_omit(count, rows) ? FIDX_UNAVAILABLE : FIDX_OK;
}

fidx_status fidx_key_prepare(const fidx_reader *r, fidx_predicate predicate,
                             const void *key, size_t size, fidx_prepared_key *out)
{
    if (!out) return FIDX_INVALID;
    *out = (fidx_prepared_key){0};
    if (!r || (!key && size)) return FIDX_INVALID;
    uint64_t hash = fx_supports(r->pipeline, predicate, size) ?
                    fx_hash(key, size, r->pipeline, r->hash, r->seed) : 0;
    *out = (fidx_prepared_key){r, hash, size, predicate};
    return FIDX_OK;
}

fidx_status fidx_probe_groups(fidx_reader *r, const fidx_prepared_key *key, uint32_t first,
                              uint32_t count, const uint32_t *rows, fidx_group_probe *out)
{
    if (!r || !key || (count && (!rows || !out))) return FIDX_INVALID;
    if (key->reader != r || first > r->groups || count > r->groups - first) return FIDX_MISMATCH;
    enum { BATCH = 32, PAGE_BATCH = 4 };
    bool fast = fx_sealed(r->version);
    bool compact = r->version == FX_V4;
    uint32_t limit = compact ? PAGE_BATCH : BATCH;
    bool tiered = fx_tiered(r->version) && fx_supports(r->pipeline, key->predicate, key->size);
    for (uint32_t done = 0; done < count;) {
        uint32_t n = count - done < limit ? count - done : limit;
        const uint8_t *views[BATCH] = {0};
        uint8_t blocks[PAGE_BATCH * FX3_PAGE];
        fidx_io_range ranges[BATCH];
        size_t pending = 0;
        if (tiered) {
            for (uint32_t i = 0; i < n; ++i) {
                const fx_entry *e = &r->directory[first + done + i];
                if (e->rows != rows[done + i] || e->rows < FIDX_MIN_ROWS || !e->tiered.filters)
                    continue;
                fx_unit unit = fx_tier_unit_ex(r->version, r->flags, FX_FILTER, e->tiered.filters,
                                           fx3_filter_index(key->hash, e->tiered.filters));
                uint64_t at = e->filter + unit.offset + (fast ? unit.record : 0);
                size_t width = fast ? FX4_FILTER : unit.size;
                views[i] = fx_view(r->storage, at, width);
                if (!views[i]) {
                    uint8_t *dst = blocks + i * (compact ? FX3_PAGE : FX3_FILTER);
                    views[i] = dst;
                    ranges[pending++] = (fidx_io_range){at, width, dst};
                }
            }
            /* On a failed batch, isolate errors per group via ordinary reads. */
            if (fx_read_ranges(r->storage, ranges, pending) != FIDX_OK)
                memset(views, 0, sizeof(views));
        }
        for (uint32_t i = 0; i < n; ++i) {
            fx_posting post;
            fidx_status status = probe_hash(r, first + done + i, rows[done + i], key, views[i], &post);
            out[done + i] = (fidx_group_probe){status, post.count};
        }
        done += n;
    }
    return FIDX_OK;
}

static fidx_status probe_posting(fidx_reader *r, uint32_t group, uint32_t rows,
                                 fidx_predicate predicate, const void *key, size_t size,
                                 fx_posting *post)
{
    *post = (fx_posting){0};
    if (!r || (!key && size)) return FIDX_INVALID;
    if (group >= r->groups || r->directory[group].rows != rows) return FIDX_MISMATCH;
    if (rows < FIDX_MIN_ROWS || !fx_supports(r->pipeline, predicate, size)) return FIDX_UNAVAILABLE;
    fidx_prepared_key prepared = {r, fx_hash(key, size, r->pipeline, r->hash, r->seed),
                                  size, predicate};
    return probe_hash(r, group, rows, &prepared, NULL, post);
}

/* The first element at `at` is below the target. Find a bracket without
 * touching the far end of a long posting when the next match is close. */
static uint32_t gallop(const uint32_t *ids, uint32_t at, uint32_t end, uint32_t target)
{
    uint32_t lo = at + 1, step = 1;
    while (step < end - at && ids[at + step] < target) {
        lo = at + step + 1;
        step *= 2; /* A row group has at most FIDX_MAX_ROWS entries. */
    }
    uint32_t hi = at + (step < end - at ? step : end - at);
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (ids[mid] < target) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

typedef uint32_t (*fx_merge_frame)(uint32_t *, uint32_t, uint32_t, uint32_t *,
                                   const uint32_t *, uint32_t);

static uint32_t scalar_frame(uint32_t *a, uint32_t na, uint32_t i, uint32_t *kept,
                             const uint32_t *b, uint32_t nb)
{
    for (uint32_t j = 0; i < na && j < nb;) {
        uint32_t x = a[i], y = b[j];
        if (x <= y) ++i;
        if (y <= x) ++j;
        if (x == y) a[(*kept)++] = x;
    }
    return i;
}

static uint32_t gallop_frame(uint32_t *a, uint32_t na, uint32_t i, uint32_t *kept,
                             const uint32_t *b, uint32_t nb)
{
    for (uint32_t j = 0; i < na && j < nb;) {
        uint32_t x = a[i], y = b[j];
        if (x < y) i = gallop(a, i, na, y);
        else if (y < x) j = gallop(b, j, nb, x);
        else {
            ++i;
            ++j;
            a[(*kept)++] = x;
        }
    }
    return i;
}

#if FX_X86_AVX2
__attribute__((target("avx2")))
static uint32_t vector_frame(uint32_t *a, uint32_t na, uint32_t i, uint32_t *kept,
                             const uint32_t *b, uint32_t nb)
{
    const uint32_t lanes = 8;
    while (nb >= lanes && i < na) {
        uint32_t x = a[i];
        if (x > b[lanes - 1]) {
            b += lanes;
            nb -= lanes;
            continue;
        }
        do {
            if (x >= b[0]) {
                __m256i v = _mm256_loadu_si256((const __m256i_u *)(const void *)b);
                bool hit = _mm256_movemask_epi8(_mm256_cmpeq_epi32(v, _mm256_set1_epi32((int)x))) != 0;
                if (hit) a[(*kept)++] = x;
            }
            ++i;
            if (i == na) return i;
            x = a[i];
        } while (x <= b[lanes - 1]);
        b += lanes;
        nb -= lanes;
    }
    return scalar_frame(a, na, i, kept, b, nb);
}
#endif

static fx_merge_frame frame_merge(uint32_t small, uint32_t large)
{
    if (large >= 16 * small) return gallop_frame;
    if (small >= 8) {
#if FX_X86_AVX2
        if (fx_avx2()) return vector_frame;
#endif
    }
    return scalar_frame;
}

/* If filtering, compact the owned candidates in place. Otherwise write exactly
 * post.count rows into the caller's already sized output. */
static fidx_status walk_v3(fx_posting post, fidx_rows *out, bool filtering)
{
    if (post.ref & FX3_INLINE) {
        uint32_t row = post.ref & ~FX3_INLINE;
        if (filtering && (out->count != 1 || out->rows[0] != row)) out->count = 0;
        else out->rows[0] = row;
        return FIDX_OK;
    }
    uint32_t ref = post.ref, remaining = post.count, base = 0;
    uint32_t rows = post.reader->directory[post.group].rows, candidate = 0, kept = 0;
    fx_merge_frame merge = filtering ? frame_merge(out->count, post.count) : NULL;
    fx3_page page;
    page.index = UINT32_MAX;
    while (remaining && (!filtering || candidate < out->count)) {
        fx3_frame frame;
        fidx_status s = get_frame(post.reader, post.group, ref, &page, &frame);
        if (s != FIDX_OK) return s;
        if (frame.remaining != remaining || frame.base != base ||
            (remaining != post.count && frame.last <= base)) return FIDX_CORRUPT;
        uint32_t n = remaining < FX3_BLOCK ? remaining : FX3_BLOCK;
        /* The checked header carries the bound and link; the compressed body
         * cannot contribute when the next candidate lies beyond this frame. */
        if (!filtering || out->rows[candidate] <= frame.last) {
            uint32_t ids[FX3_BLOCK];
            if (!fx3_decode_frame(frame, rows, ids) ||
                (remaining != post.count && ids[0] <= base)) return FIDX_CORRUPT;
            if (!filtering) memcpy(out->rows + post.count - remaining, ids, n * sizeof(*ids));
            else candidate = merge(out->rows, out->count, candidate, &kept, ids, n);
        }
        remaining -= n;
        base = frame.last;
        ref = frame.next;
    }
    if (filtering) out->count = kept;
    return FIDX_OK;
}

struct fidx_scratch {
    fx_posting *posts;
    uint32_t *rows;
    size_t term_capacity;
    uint32_t row_capacity;
};

fidx_status fidx_scratch_open(fidx_scratch **out)
{
    if (!out) return FIDX_INVALID;
    *out = calloc(1, sizeof(**out));
    return *out ? FIDX_OK : FIDX_NOMEM;
}

fidx_status fidx_scratch_reserve(fidx_scratch *s, uint32_t rows, size_t terms)
{
    if (!s || rows > FIDX_MAX_ROWS || terms > SIZE_MAX / sizeof(*s->posts)) return FIDX_INVALID;
    if (rows > s->row_capacity) {
        uint32_t *ids = realloc(s->rows, (size_t)rows * sizeof(*ids));
        if (!ids) return FIDX_NOMEM;
        s->rows = ids;
        s->row_capacity = rows;
    }
    if (terms > s->term_capacity) {
        fx_posting *posts = realloc(s->posts, terms * sizeof(*posts));
        if (!posts) return FIDX_NOMEM;
        s->posts = posts;
        s->term_capacity = terms;
    }
    return FIDX_OK;
}

void fidx_scratch_close(fidx_scratch *s)
{
    if (!s) return;
    free(s->rows);
    free(s->posts);
    free(s);
}

static fidx_status decode_posting(fx_posting post, fidx_rows *out, fidx_scratch *scratch)
{
    uint32_t count = post.count;
    if (!count) return FIDX_OK;
    if (scratch && count > scratch->row_capacity) return FIDX_NOMEM;
    uint32_t *ids = scratch ? scratch->rows : malloc((size_t)count * sizeof(*ids));
    if (!ids) return FIDX_NOMEM;
    if (post.reader) {
        fidx_rows decoded = {ids, count};
        fidx_status s = walk_v3(post, &decoded, false);
        if (s == FIDX_OK) *out = decoded;
        else if (!scratch) free(ids);
        return s;
    }
    for (uint32_t i = 0, row = 0, delta; i < count; ++i) {
        if (!fx_getvar(&post.cursor, post.end, &delta)) {
            if (!scratch) free(ids);
            return FIDX_CORRUPT;
        }
        row += delta;
        ids[i] = row;
    }
    *out = (fidx_rows){ids, count};
    return FIDX_OK;
}

static fidx_status lookup(fidx_reader *r, uint32_t group, uint32_t rows,
                          fidx_predicate predicate, const void *key, size_t size,
                          fidx_scratch *scratch, fidx_rows *out)
{
    if (!out) return FIDX_INVALID;
    *out = (fidx_rows){0};
    fx_posting post;
    fidx_status status = probe_posting(r, group, rows, predicate, key, size, &post);
    if (status == FIDX_UNAVAILABLE) out->count = post.count;
    return status == FIDX_OK ? decode_posting(post, out, scratch) : status;
}

fidx_status fidx_lookup(fidx_reader *r, uint32_t group, uint32_t rows,
                        fidx_predicate predicate, const void *key, size_t size, fidx_rows *out)
{
    return lookup(r, group, rows, predicate, key, size, NULL, out);
}

fidx_status fidx_lookup_into(fidx_reader *r, uint32_t group, uint32_t rows,
                             fidx_predicate predicate, const void *key, size_t size,
                             fidx_scratch *scratch, fidx_rows *out)
{
    if (out) *out = (fidx_rows){0};
    return scratch ? lookup(r, group, rows, predicate, key, size, scratch, out) : FIDX_INVALID;
}

static void sift_cost(fx_posting *posts, size_t root, size_t n)
{
    fx_posting saved = posts[root];
    while (root < n / 2) {
        size_t child = 2 * root + 1;
        if (child + 1 < n && posts[child].count < posts[child + 1].count) ++child;
        if (saved.count >= posts[child].count) break;
        posts[root] = posts[child];
        root = child;
    }
    posts[root] = saved;
}

static void sort_cost(fx_posting *posts, size_t n)
{
    for (size_t i = n / 2; i; --i) sift_cost(posts, i - 1, n);
    while (n > 1) {
        fx_posting largest = posts[0];
        posts[0] = posts[--n];
        posts[n] = largest;
        sift_cost(posts, 0, n);
    }
}

/* Walk the larger posting in place. Stop as soon as no candidate remains. */
static bool intersect_posting(fidx_rows *out, fx_posting post)
{
    uint32_t candidate = 0, kept = 0, row = 0;
    for (uint32_t i = 0, delta; i < post.count && candidate < out->count; ++i) {
        if (!fx_getvar(&post.cursor, post.end, &delta)) return false;
        row += delta;
        while (candidate < out->count && out->rows[candidate] < row) ++candidate;
        if (candidate < out->count && out->rows[candidate] == row) {
            out->rows[kept++] = row;
            ++candidate;
        }
    }
    out->count = kept;
    return true;
}

static fidx_status intersect(uint32_t group, uint32_t rows, const fidx_term *terms,
                             size_t term_count, fidx_scratch *scratch, fidx_rows *out)
{
    if (!out) return FIDX_INVALID;
    *out = (fidx_rows){0};
    if (!terms && term_count) return FIDX_INVALID;
    if (term_count > SIZE_MAX / sizeof(fx_posting)) return FIDX_INVALID;
    if (scratch && term_count > scratch->term_capacity) return FIDX_NOMEM;
    const uint8_t *source = NULL;
    for (size_t i = 0; i < term_count; ++i) {
        if (!terms[i].index) continue;
        if (source && memcmp(source, terms[i].index->source, FIDX_SOURCE_BYTES)) return FIDX_MISMATCH;
        source = terms[i].index->source;
    }
    fx_posting local[8];
    fx_posting *posts = !term_count ? local : scratch ? scratch->posts :
                         term_count <= sizeof(local) / sizeof(*local) ? local :
                         malloc(term_count * sizeof(*posts));
    if (!posts) return FIDX_NOMEM;
    size_t usable = 0;
    fidx_status status = FIDX_UNAVAILABLE;
    /* The same group stays cached on every handle until this call returns. */
    for (size_t i = 0; i < term_count; ++i) {
        fidx_term t = terms[i];
        if (!t.index) continue;
        fx_posting post;
        if (probe_posting(t.index, group, rows, t.predicate, t.key, t.key_size, &post) != FIDX_OK)
            continue;
        if (!post.count) {
            status = FIDX_OK;
            goto done;
        }
        posts[usable++] = post;
    }
    if (!usable) goto done;
    sort_cost(posts, usable);
    if (usable == 1 && (uint64_t)posts[0].count * 1000 > rows) goto done;
    status = decode_posting(posts[0], out, scratch);
    if (status == FIDX_OK) {
        for (size_t i = 1; i < usable && out->count; ++i) {
            status = posts[i].reader ? walk_v3(posts[i], out, true) :
                     intersect_posting(out, posts[i]) ? FIDX_OK : FIDX_CORRUPT;
            if (status != FIDX_OK) break;
        }
        if (status == FIDX_OK && (uint64_t)out->count * 1000 > rows) status = FIDX_UNAVAILABLE;
    }
    if (status != FIDX_OK || !out->count) {
        if (scratch) *out = (fidx_rows){0};
        else fidx_rows_free(out);
    }
done:
    if (!scratch && posts != local) free(posts);
    return status;
}

fidx_status fidx_and(uint32_t group, uint32_t rows, const fidx_term *terms,
                     size_t term_count, fidx_rows *out)
{
    return intersect(group, rows, terms, term_count, NULL, out);
}

fidx_status fidx_and_into(uint32_t group, uint32_t rows, const fidx_term *terms,
                          size_t term_count, fidx_scratch *scratch, fidx_rows *out)
{
    if (out) *out = (fidx_rows){0};
    return scratch ? intersect(group, rows, terms, term_count, scratch, out) : FIDX_INVALID;
}
