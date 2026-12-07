#include "v3.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { FX_TEMP_BYTES = sizeof(".fidx.tmp.") + 32 };

struct fidx_writer {
    int fd, parent, filter_fd;
    char *name, temp[FX_TEMP_BYTES], filter_temp[FX_TEMP_BYTES];
    uint8_t source[FIDX_SOURCE_BYTES];
    char *column, *text;
    fx_pipeline pipeline;
    fidx_hash hash;
    uint8_t version;
    uint16_t flags;
    uint64_t seed, position;
    uint32_t groups, next, seen, identity;
    uint32_t *rows, *sizes;
    fx_slot_map map;
    uint32_t *counts, *row_slots, *cursor, *ids;
    size_t counts_cap, row_cap, cursor_cap, ids_cap;
    fx_buf group, offsets, posts, checkpoints;
    fx3_layout *layouts;
    fx3_pair *pairs;
    fx3_pair *radix;
    uint32_t radix_capacity;
    uint32_t pair_count, pair_capacity;
    uint64_t filter_bytes;
    fidx_group_stats stats;
    bool active, poisoned, published;
};

struct fidx_built_group {
    const fidx_writer *writer;
    uint32_t index;
    fx3_layout layout;
    fidx_group_stats stats;
    fx_buf directory, pages, filters;
};

static bool healthy(const fidx_writer *w)
{
    return w && !w->poisoned && !w->published;
}

static int open_parent(const char *path, const char *slash)
{
    if (!slash) return open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (slash == path) return open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char *directory = strndup(path, (size_t)(slash - path));
    if (!directory) return -1;
    int fd = open(directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    free(directory);
    return fd;
}

static int create_temp(int parent, char name[FX_TEMP_BYTES])
{
    static const char prefix[] = ".fidx.tmp.";
    static const char hex[] = "0123456789abcdef";
    int rng = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (rng < 0) return -1;
    memcpy(name, prefix, sizeof(prefix) - 1);
    name[FX_TEMP_BYTES - 1] = 0;
    int fd = -1;
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint8_t bytes[16];
        size_t fill = 0;
        while (fill < sizeof(bytes)) {
            ssize_t got = read(rng, bytes + fill, sizeof(bytes) - fill);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) goto done;
            fill += (size_t)got;
        }
        for (size_t i = 0; i < sizeof(bytes); ++i) {
            name[sizeof(prefix) - 1 + i * 2] = hex[bytes[i] >> 4];
            name[sizeof(prefix) + i * 2] = hex[bytes[i] & 15];
        }
        fd = openat(parent, name, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST) break;
    }
done:
    close(rng);
    return fd;
}

void fidx_writer_close(fidx_writer *w)
{
    if (!w) return;
    if (w->fd >= 0) {
        close(w->fd);
        if (!w->published) unlinkat(w->parent, w->temp, 0);
    }
    if (w->filter_fd >= 0) {
        close(w->filter_fd);
        if (*w->filter_temp) unlinkat(w->parent, w->filter_temp, 0);
    }
    if (w->parent >= 0) close(w->parent);
    free(w->name);
    free(w->column);
    free(w->text);
    free(w->rows);
    free(w->sizes);
    free(w->counts);
    free(w->row_slots);
    free(w->cursor);
    free(w->ids);
    free(w->group.p);
    free(w->offsets.p);
    free(w->posts.p);
    free(w->checkpoints.p);
    free(w->layouts);
    free(w->pairs);
    free(w->radix);
    free(w);
}

fidx_status fidx_writer_open(fidx_writer **out, const char *path,
                            const uint8_t source[FIDX_SOURCE_BYTES],
                            const char *column, const char *text, uint64_t seed,
                            uint32_t groups, const uint32_t *rows)
{
    return fidx_writer_open_hash(out, path, source, column, text, FIDX_HASH_FNV_MIX,
                                 seed, groups, rows);
}

fidx_status fidx_writer_open_hash(fidx_writer **out, const char *path,
                                 const uint8_t source[FIDX_SOURCE_BYTES],
                                 const char *column, const char *text, fidx_hash hash,
                                 uint64_t seed, uint32_t groups, const uint32_t *rows)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !*path || !source || !column || !*column || !text || !fx_valid_hash(hash) ||
        groups > FIDX_MAX_GROUPS || (groups && !rows))
        return FIDX_INVALID;
    size_t column_len = strlen(column), pipe_len = strlen(text);
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    size_t header = fx_header_size(groups, column_len, pipe_len);
    fx_pipeline pipeline;
    if (column_len > FX_COLUMN_MAX || pipe_len > FX_PIPE_MAX || !header || !*name ||
        !strcmp(name, ".") || !strcmp(name, "..") || !fx_parse(text, &pipeline))
        return FIDX_INVALID;
    for (uint32_t g = 0; g < groups; ++g)
        if (rows[g] > FIDX_MAX_ROWS) return FIDX_INVALID;
    fidx_writer *w = calloc(1, sizeof(*w));
    if (!w) return FIDX_NOMEM;
    w->fd = -1;
    w->parent = -1;
    w->filter_fd = -1;
    w->name = strdup(name);
    w->column = strdup(column);
    w->text = strdup(text);
    w->rows = groups ? malloc((size_t)groups * sizeof(*rows)) : NULL;
    w->sizes = groups ? calloc(groups, sizeof(*w->sizes)) : NULL;
    if (!w->name || !w->column || !w->text ||
        (groups && !(w->rows && w->sizes))) {
        fidx_writer_close(w);
        return FIDX_NOMEM;
    }
    memcpy(w->source, source, FIDX_SOURCE_BYTES);
    if (groups) memcpy(w->rows, rows, (size_t)groups * sizeof(*rows));
    w->seed = seed;
    w->hash = hash;
    w->version = FX_V2;
    w->groups = groups;
    w->pipeline = pipeline;
    w->position = header;
    w->identity = fx_identity(source, column, text, hash, seed);
    w->parent = open_parent(path, slash);
    if (w->parent >= 0) w->fd = create_temp(w->parent, w->temp);
    if (w->fd < 0) {
        fidx_writer_close(w);
        return FIDX_IO;
    }
    if (hash == FIDX_HASH_XXH3_64) {
        fidx_status status = fidx_writer_use_v3(w);
        if (status != FIDX_OK) {
            fidx_writer_close(w);
            return status;
        }
    }
    *out = w;
    return FIDX_OK;
}

fidx_status fidx_writer_set_bitmap_mode(fidx_writer *w, fidx_bitmap_mode mode)
{
    if (!healthy(w) || w->active || w->next || fx_tiered(w->version) ||
        (mode != FIDX_BITMAP_AUTO && mode != FIDX_BITMAP_RAW)) return FIDX_INVALID;
    w->version = mode == FIDX_BITMAP_RAW ? FX_V1 : FX_V2;
    return FIDX_OK;
}

static fidx_status select_tiered(fidx_writer *w, uint8_t version)
{
    if (!healthy(w) || w->active || w->next) return FIDX_INVALID;
    if (!w->layouts && w->groups) {
        w->layouts = calloc(w->groups, sizeof(*w->layouts));
        if (!w->layouts) return FIDX_NOMEM;
    }
    w->version = version;
    w->flags = 0;
    w->position = fx3_header_size(w->groups, strlen(w->column), strlen(w->text));
    return FIDX_OK;
}

fidx_status fidx_writer_use_v3(fidx_writer *w) { return select_tiered(w, FX_V3); }
fidx_status fidx_writer_use_v4(fidx_writer *w) { return select_tiered(w, FX_V4); }
fidx_status fidx_writer_use_v5(fidx_writer *w) { return select_tiered(w, FX_V5); }
fidx_status fidx_writer_use_v6(fidx_writer *w)
{
    fidx_status status = select_tiered(w, FX_V6);
    if (status == FIDX_OK) w->flags = FX_LAYOUT_FLAGS;
    return status;
}

fidx_status fidx_writer_set_layout_flags(fidx_writer *w, uint16_t flags)
{
    if (!healthy(w) || w->version != FX_V6 || w->active || w->next ||
        (flags & ~FX_LAYOUT_FLAGS)) return FIDX_INVALID;
    w->flags = flags;
    return FIDX_OK;
}

fidx_status fidx_writer_skip(fidx_writer *w)
{
    if (!healthy(w) || w->active || w->next == w->groups ||
        w->rows[w->next] >= FIDX_MIN_ROWS) return FIDX_INVALID;
    w->stats = (fidx_group_stats){0};
    ++w->next;
    return FIDX_OK;
}

static bool reserve_rows(uint32_t **data, size_t *capacity, uint32_t count)
{
    if (count <= *capacity) return true;
    uint32_t *next = realloc(*data, (size_t)count * sizeof(*next));
    if (!next) return false;
    *data = next;
    *capacity = count;
    return true;
}

fidx_status fidx_writer_begin(fidx_writer *w)
{
    if (!healthy(w) || w->active || w->next == w->groups ||
        w->rows[w->next] < FIDX_MIN_ROWS) return FIDX_INVALID;
    uint32_t rows = w->rows[w->next];
    w->seen = w->pair_count = 0;
    if (fx_tiered(w->version)) {
        w->active = true;
        return FIDX_OK;
    }
    w->map = fx_slot_map_for(rows);
    if (!reserve_rows(&w->counts, &w->counts_cap, w->map.slots) ||
        !reserve_rows(&w->row_slots, &w->row_cap, rows)) {
        w->poisoned = true;
        return FIDX_NOMEM;
    }
    memset(w->counts, 0, (size_t)w->map.slots * sizeof(*w->counts));
    w->active = true;
    return FIDX_OK;
}

static bool reserve_pairs(fidx_writer *w, uint32_t next)
{
    if (next <= w->pair_capacity) return true;
    uint32_t limit = w->rows[w->next];
    uint32_t capacity = w->pair_capacity ? w->pair_capacity : 256;
    while (capacity < next) capacity *= 2;
    if (capacity > limit) capacity = limit;
    fx3_pair *p = realloc(w->pairs, (size_t)capacity * sizeof(*p));
    if (!p) {
        w->poisoned = true;
        return false;
    }
    w->pairs = p;
    w->pair_capacity = capacity;
    return true;
}

static inline void add_hash(fidx_writer *w, uint64_t hash, bool tiered)
{
    if (tiered) {
        w->pairs[w->pair_count++] = (fx3_pair){hash, w->seen++};
    } else {
        uint32_t slot = fx_slot(hash, w->map);
        w->row_slots[w->seen++] = slot;
        ++w->counts[slot];
    }
}

static inline void add_null(fidx_writer *w, bool tiered)
{
    if (!tiered) w->row_slots[w->seen] = UINT32_MAX;
    ++w->seen;
}

fidx_status fidx_writer_add(fidx_writer *w, const void *key, size_t size)
{
    if (!healthy(w) || !w->active || w->seen == w->rows[w->next] || (!key && size))
        return FIDX_INVALID;
    bool tiered = fx_tiered(w->version);
    if (key) {
        if (tiered && !reserve_pairs(w, w->pair_count + 1)) return FIDX_NOMEM;
        add_hash(w, fx_hash(key, size, w->pipeline, w->hash, w->seed), tiered);
    } else add_null(w, tiered);
    return FIDX_OK;
}

/* Dispatched once per Arrow batch. Keep signed native-endian loads and check
 * every offset, including null entries. Never hash before checking its range. */
#define FX_BATCH_LOOP(TYPE, NULLABLE, SLICED, HASH, TIERED) do {               \
    const uint8_t *position = offsets;                                         \
    position += (size_t)start * sizeof(TYPE);                                  \
    TYPE previous;                                                            \
    memcpy(&previous, position, sizeof(previous));                            \
    if (previous < 0 || (uint64_t)previous > size) return FIDX_INVALID;         \
    for (size_t i = start; i < (size_t)end; ++i) {                             \
        TYPE next;                                                            \
        position += sizeof(next);                                             \
        memcpy(&next, position, sizeof(next));                                 \
        if (next < previous || (uint64_t)next > size) {                        \
            w->poisoned = true;                                               \
            return FIDX_INVALID;                                              \
        }                                                                     \
        if (!(NULLABLE) || (valid[i / 8] & (1u << (i % 8)))) {                 \
            fidx_key_view key = {bytes + (size_t)previous,                    \
                                 (size_t)(next - previous)};                 \
            if (SLICED) key = fx_slice(key, w->pipeline);                     \
            add_hash(w, HASH(key.data, key.size, w->seed), TIERED);           \
        } else {                                                              \
            add_null(w, TIERED);                                               \
        }                                                                     \
        previous = next;                                                      \
    }                                                                         \
    return FIDX_OK;                                                           \
} while (0)

#define FX_BATCH_HASH(TYPE, NULLABLE, SLICED, TIERED) do {                     \
    if (w->hash == FIDX_HASH_XXH64)                                            \
        FX_BATCH_LOOP(TYPE, NULLABLE, SLICED, fx_xxh64, TIERED);                \
    if ((TIERED) && w->hash == FIDX_HASH_XXH3_64)                               \
        FX_BATCH_LOOP(TYPE, NULLABLE, SLICED, fx_xxh3, TIERED);                 \
    FX_BATCH_LOOP(TYPE, NULLABLE, SLICED, fx_fnv, TIERED);                      \
} while (0)

#define FX_BATCH_SLICE(TYPE, NULLABLE, TIERED) do {                            \
    if (w->pipeline.sliced) FX_BATCH_HASH(TYPE, NULLABLE, true, TIERED);        \
    FX_BATCH_HASH(TYPE, NULLABLE, false, TIERED);                              \
} while (0)

#define FX_BATCH_WIDTH(TIERED) do {                                           \
    if (width == 4) {                                                         \
        if (valid) FX_BATCH_SLICE(int32_t, true, TIERED);                       \
        FX_BATCH_SLICE(int32_t, false, TIERED);                                \
    }                                                                         \
    if (valid) FX_BATCH_SLICE(int64_t, true, TIERED);                           \
    FX_BATCH_SLICE(int64_t, false, TIERED);                                    \
} while (0)

fidx_status fidx_writer_batch(fidx_writer *w, uint32_t count, const void *offsets,
                              size_t offsets_size, unsigned width, const void *data, size_t size,
                              const uint8_t *valid, size_t validity_size, uint32_t start)
{
    uint64_t end = (uint64_t)start + count;
    if (!healthy(w) || !w->active || !offsets || (width != 4 && width != 8) ||
        (!data && size) || count > w->rows[w->next] - w->seen ||
        end + 1 > offsets_size / width ||
        (valid ? (end + 7) / 8 > validity_size : validity_size != 0)) return FIDX_INVALID;
    const uint8_t *bytes = data ? data : (const uint8_t *)"";
    if (fx_tiered(w->version)) {
        if (!reserve_pairs(w, w->pair_count + count)) return FIDX_NOMEM;
        FX_BATCH_WIDTH(true);
    }
    FX_BATCH_WIDTH(false);
}

#undef FX_BATCH_WIDTH
#undef FX_BATCH_SLICE
#undef FX_BATCH_HASH
#undef FX_BATCH_LOOP

/* Counted buckets turn row-order input into contiguous sorted postings.
 * Do not give omitted buckets storage in the row-ID array. */
static bool encode_group(fidx_writer *w, fx_buf *out)
{
    uint32_t rows = w->rows[w->next], slots = w->map.slots, retained = 0, occupied = 0;
    uint32_t omit_above = rows * 3 / 100;
    if (!reserve_rows(&w->cursor, &w->cursor_cap, slots)) return false;
    uint32_t *cursor = w->cursor;
    fx_buf *offsets = &w->offsets, *posts = &w->posts, *checkpoints = &w->checkpoints;
    offsets->n = posts->n = checkpoints->n = out->n = 0;
    fidx_group_stats stats = {0};
    uint32_t cards[FX_ROAR_MAX] = {0};
    for (uint32_t s = 0; s < slots; ++s) {
        uint32_t count = w->counts[s];
        cursor[s] = retained;
        occupied += count != 0;
        cards[s >> FX_ROAR_SHIFT] += count != 0;
        if (count > stats.largest_slot) stats.largest_slot = count;
        if (count > omit_above) {
            ++stats.omitted_slots;
            stats.omitted_rows += count;
        } else {
            retained += count;
        }
    }
    if (!reserve_rows(&w->ids, &w->ids_cap, retained)) return false;
    uint32_t *ids = w->ids;
    if (retained) {
        for (uint32_t r = 0; r < rows; ++r) {
            uint32_t slot = w->row_slots[r];
            if (slot != UINT32_MAX && w->counts[slot] <= omit_above) ids[cursor[slot]++] = r;
        }
    }
    uint32_t blocks = fx_ceil(slots, FX_ROAR_SPAN);
    size_t raw_size = fx_bitmap_bytes(slots), roar_size = fx_roar_size(cards, blocks);
    bool roaring = w->version == FX_V2 && roar_size < raw_size;
    size_t fixed = FX_GROUP_HEADER + (roaring ? roar_size : raw_size);
    if (!fx_grow(out, fixed)) return false;
    out->n = fixed;
    uint8_t *bits = out->p + FX_GROUP_HEADER, *rank = NULL;
    if (roaring) {
        fx_roar_encode(bits, w->counts, slots, cards, blocks);
    } else {
        memset(bits, 0, raw_size);
        rank = bits + slots / 8;
    }
    uint32_t ordinal = 0, previous_offset = 0;
    for (uint32_t s = 0; s < slots; ++s) {
        if (rank && s % FX_RANK == 0) fx_put32(rank + (size_t)(s / FX_RANK) * 4, ordinal);
        uint32_t count = w->counts[s];
        if (!count) continue;
        if (rank) bits[s / 8] |= (uint8_t)(1u << (s % 8));
        uint32_t offset = (uint32_t)posts->n;
        if (!fx_var(offsets, offset - previous_offset)) return false;
        if (ordinal % FX_STRIDE == 0) {
            uint8_t entry[8];
            fx_put32(entry, (uint32_t)offsets->n);
            fx_put32(entry + 4, offset);
            if (!fx_append(checkpoints, entry, sizeof(entry))) return false;
        }
        ++ordinal;
        previous_offset = offset;
        if (!fx_var(posts, count)) return false;
        if (count > omit_above) continue;
        uint32_t previous_row = 0;
        for (uint32_t i = cursor[s] - count; i < cursor[s]; ++i) {
            if (!fx_var(posts, ids[i] - previous_row)) return false;
            previous_row = ids[i];
        }
    }
    fx_put32(out->p, occupied);
    fx_put32(out->p + 4, (uint32_t)offsets->n);
    fx_put32(out->p + 8, (uint32_t)posts->n);
    fx_put32(out->p + 12, w->next | (roaring ? (uint32_t)FX_GROUP_ROARING << FX_GROUP_TAG_SHIFT : 0));
    if (!fx_append(out, offsets->p, offsets->n) ||
        !fx_append(out, checkpoints->p, checkpoints->n) ||
        !fx_append(out, posts->p, posts->n)) return false;
    uint8_t crc[FX_CRC];
    fx_put32(crc, fx_crc_extend(fx_version_identity(w->identity, w->version), out->p, out->n));
    if (!fx_append(out, crc, sizeof(crc))) return false;
    stats.occupied_slots = occupied;
    w->stats = stats;
    return true;
}

static fidx_status encode_v3_group(fidx_writer *w, uint32_t group,
                                   fx_buf *directory, fx_buf *pages, fx_buf *filters,
                                   fx3_layout *layout, fidx_group_stats *stats)
{
    uint32_t identity = fx_version_identity(w->identity, w->version);
    if (w->pair_count > 24 && w->pair_count > w->radix_capacity) {
        fx3_pair *p = realloc(w->radix, (size_t)w->pair_count * sizeof(*p));
        if (!p) return FIDX_NOMEM;
        w->radix = p;
        w->radix_capacity = w->pair_count;
    }
    fx3_sort_pairs(w->pairs, w->radix, w->pair_count);
    return fx3_encode(w->pairs, w->pair_count, identity, group, w->version, w->flags,
                      directory, pages, filters, layout, stats) ? FIDX_OK : FIDX_NOMEM;
}

static fidx_status write_v3_group(fidx_writer *w, const fx_buf *directory,
                                  const fx_buf *pages, const fx_buf *filters)
{
    if (filters->n && w->filter_fd < 0) {
        int fd = create_temp(w->parent, w->filter_temp);
        if (fd < 0) return FIDX_IO;
        w->filter_fd = fd;
        if (unlinkat(w->parent, w->filter_temp, 0) < 0) return FIDX_IO;
        *w->filter_temp = 0;
    }
    if ((filters->n && !fx_write(w->filter_fd, filters->p, filters->n, w->filter_bytes)) ||
        !fx_write(w->fd, directory->p, directory->n, w->position) ||
        !fx_write(w->fd, pages->p, pages->n, w->position + directory->n))
        return FIDX_IO;
    w->position += directory->n + pages->n;
    w->filter_bytes += filters->n;
    return FIDX_OK;
}

void fidx_built_group_free(fidx_built_group *group)
{
    if (!group) return;
    free(group->directory.p);
    free(group->pages.p);
    free(group->filters.p);
    free(group);
}

fidx_status fidx_build_group(const fidx_writer *writer, uint32_t group,
                             const fidx_binary_batch *batches, size_t count,
                             fidx_built_group **out)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!writer || !fx_tiered(writer->version) || group >= writer->groups ||
        writer->rows[group] < FIDX_MIN_ROWS || !batches || !count) return FIDX_INVALID;
    uint32_t rows = writer->rows[group];
    fidx_writer local = {
        .version = writer->version, .flags = writer->flags, .rows = &rows, .groups = 1, .hash = writer->hash,
        .seed = writer->seed, .identity = writer->identity, .pipeline = writer->pipeline,
        .active = true
    };
    fidx_built_group *built = calloc(1, sizeof(*built));
    if (!built) return FIDX_NOMEM;
    fidx_status status = FIDX_OK;
    for (size_t i = 0; i < count && status == FIDX_OK; ++i) {
        const fidx_binary_batch *b = &batches[i];
        status = fidx_writer_batch(&local, b->count, b->offsets, b->offsets_size,
                                   b->offset_width, b->data, b->data_size,
                                   b->validity, b->validity_size, b->start);
    }
    if (status == FIDX_OK) {
        if (local.seen != rows) status = FIDX_INVALID;
        else status = encode_v3_group(&local, group, &built->directory, &built->pages,
                                      &built->filters, &built->layout, &built->stats);
    }
    free(local.pairs);
    free(local.radix);
    if (status != FIDX_OK) {
        fidx_built_group_free(built);
        return status;
    }
    built->writer = writer;
    built->index = group;
    *out = built;
    return FIDX_OK;
}

fidx_status fidx_writer_append_group(fidx_writer *w, const fidx_built_group *group)
{
    if (!healthy(w) || !fx_tiered(w->version) || w->active || w->next >= w->groups ||
        !group || group->writer != w || group->index != w->next) return FIDX_INVALID;
    fidx_status status = write_v3_group(w, &group->directory, &group->pages, &group->filters);
    if (status != FIDX_OK) w->poisoned = true;
    else {
        w->stats = group->stats;
        w->layouts[w->next++] = group->layout;
    }
    return status;
}

fidx_status fidx_writer_end(fidx_writer *w)
{
    if (!healthy(w) || !w->active || w->seen != w->rows[w->next]) return FIDX_INVALID;
    fx_buf *group = &w->group;
    fidx_status status = FIDX_OK;
    if (fx_tiered(w->version)) {
        status = encode_v3_group(w, w->next, group, &w->posts, &w->offsets,
                                 &w->layouts[w->next], &w->stats);
        if (status == FIDX_OK) status = write_v3_group(w, group, &w->posts, &w->offsets);
    } else if (!encode_group(w, group)) status = FIDX_NOMEM;
    else if (!fx_write(w->fd, group->p, group->n, w->position)) status = FIDX_IO;
    if (status == FIDX_OK) {
        if (!fx_tiered(w->version)) {
            w->sizes[w->next] = (uint32_t)group->n;
            w->position += group->n;
        }
        ++w->next;
    } else {
        w->poisoned = true;
    }
    w->active = false;
    return status;
}

fidx_group_stats fidx_writer_group_stats(const fidx_writer *w)
{
    return w ? w->stats : (fidx_group_stats){0};
}

static bool sync_fd(int fd)
{
    int result;
    do result = fsync(fd); while (result < 0 && errno == EINTR);
    return result == 0;
}

static bool copy_extent(int from, uint64_t start, uint64_t size, int to, uint64_t at)
{
    uint8_t bytes[64 * 1024];
    for (uint64_t offset = 0; offset < size;) {
        uint64_t left = size - offset;
        size_t n = left < sizeof(bytes) ? (size_t)left : sizeof(bytes);
        if (fx_read(from, bytes, n, start + offset) != FIDX_OK ||
            !fx_write(to, bytes, n, at + offset)) return false;
        offset += n;
    }
    return true;
}

static bool seal_file(int fd, uint64_t end)
{
    uint8_t bytes[64 * 1024];
    uint32_t crc = 0;
    for (uint64_t at = 0; at < end;) {
        size_t n = end - at < sizeof(bytes) ? (size_t)(end - at) : sizeof(bytes);
        if (fx_read(fd, bytes, n, at) != FIDX_OK) return false;
        crc = fx_crc32c(crc, bytes, n);
        at += n;
    }
    fx_put32(bytes, crc);
    return fx_write(fd, bytes, FX_CRC, end);
}

static fidx_status write_column_header(const fidx_writer *w, int fd, uint64_t at)
{
    size_t column = strlen(w->column), pipe = strlen(w->text);
    bool tiered = fx_tiered(w->version);
    size_t size = tiered ? fx3_header_size(w->groups, column, pipe) :
                         fx_header_size(w->groups, column, pipe);
    uint8_t *header = calloc(1, size);
    if (!header) return FIDX_NOMEM;
    memcpy(header, "FIDX", 4);
    header[4] = w->version;
    header[6] = (uint8_t)w->flags;
    header[7] = (uint8_t)(w->flags >> 8);
    fx_put32(header + 8, (uint32_t)size);
    fx_put64(header + 12, w->position + w->filter_bytes);
    fx_put32(header + 20, w->groups);
    header[24] = (uint8_t)w->hash;
    header[25] = tiered ? FX_REP_TIERED : w->version == FX_V1 ? FX_REP_RAW : FX_REP_TAGGED;
    fx_put64(header + 28, w->seed);
    memcpy(header + 36, w->source, FIDX_SOURCE_BYTES);
    fx_put32(header + 68, (uint32_t)column);
    /* Pipeline length follows the column bytes, after the 72-byte prefix. */
    memcpy(header + FX_HEADER, w->column, column);
    fx_put32(header + FX_HEADER + column, (uint32_t)pipe);
    memcpy(header + FX_HEADER + column + 4, w->text, pipe);
    uint8_t *p = header + FX_HEADER + column + 4 + pipe;
    if (tiered) {
        for (uint32_t g = 0; g < w->groups; ++g, p += FX3_ENTRY) {
            fx_put32(p, w->rows[g]);
            fx_put32(p + 4, w->layouts[g].buckets);
            fx_put32(p + 8, w->layouts[g].pages);
            fx_put32(p + 12, w->layouts[g].filters);
        }
    } else {
        for (uint32_t g = 0; g < w->groups; ++g, p += 4) fx_put32(p, w->rows[g]);
        for (uint32_t g = 0; g < w->groups; ++g) {
            uint32_t value = w->sizes[g];
            while (value >= 128) {
                *p++ = (uint8_t)((value & 127) | 128);
                value >>= 7;
            }
            *p++ = (uint8_t)value;
        }
    }
    if (!fx_sealed(w->version)) fx_put32(header + size - FX_CRC, fx_crc(header, size - FX_CRC));
    bool written = fx_write(fd, header, size, at);
    free(header);
    return written ? FIDX_OK : FIDX_IO;
}

fidx_status fidx_writer_commit(fidx_writer *w)
{
    if (!healthy(w) || w->active || w->next != w->groups) return FIDX_INVALID;
    fidx_status status = write_column_header(w, w->fd, 0);
    if (status != FIDX_OK) return status;
    if (!copy_extent(w->filter_fd, 0, w->filter_bytes, w->fd, w->position)) return FIDX_IO;
    if (fx_sealed(w->version) && !seal_file(w->fd, w->position + w->filter_bytes)) return FIDX_IO;
    if (!sync_fd(w->fd)) return FIDX_IO;
    if (renameat(w->parent, w->temp, w->parent, w->name) == 0) w->published = true;
    return w->published && sync_fd(w->parent) ? FIDX_OK : FIDX_IO;
}

static int compare_columns(const void *a, const void *b)
{
    fidx_writer *const *left = a, *const *right = b;
    return strcmp((*left)->column, (*right)->column);
}

static fidx_status assemble_column(const fidx_writer *w, int fd, uint64_t at)
{
    fidx_status status = write_column_header(w, fd, at);
    if (status != FIDX_OK) return status;
    uint64_t start = fx3_header_size(w->groups, strlen(w->column), strlen(w->text));
    return copy_extent(w->fd, start, w->position - start, fd, at + start) &&
           copy_extent(w->filter_fd, 0, w->filter_bytes, fd, at + w->position) ? FIDX_OK : FIDX_IO;
}

static uint64_t payload_start(const fidx_writer *w)
{
    return fx3_header_size(w->groups, strlen(w->column), strlen(w->text));
}

static uint64_t column_bytes(const fidx_writer *w, bool shared)
{
    return w->position + w->filter_bytes - (shared ? payload_start(w) : 0);
}

static fidx_status commitBlock(const char *path, fidx_writer *const *writers, size_t count,
                              const void *map, size_t map_size)
{
    if (!path || !*path || !writers || !count || count > FX_BLOCK_COLUMNS) return FIDX_INVALID;
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    if (!*name || !strcmp(name, ".") || !strcmp(name, "..")) return FIDX_INVALID;
    fidx_writer *columns[FX_BLOCK_COLUMNS];
    const fidx_writer *first = writers[0];
    if (!healthy(first)) return FIDX_INVALID;
    bool shared = first->version == FX_V6, sealed = fx_sealed(first->version);
    const uint32_t kPrefix = shared ? FX_SHARED_PREFIX : map_size ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX;
    uint64_t header_size = kPrefix + (shared ? (uint64_t)first->groups * 4 : FX_CRC);
    if (map_size && !sealed) return FIDX_INVALID;
    for (size_t i = 0; i < count; ++i) {
        fidx_writer *w = writers[i];
        if (!healthy(w) || w->active || !fx_tiered(w->version) || w->next != w->groups ||
            fx_sealed(w->version) != sealed || (w->version == FX_V6) != shared ||
            w->groups != first->groups || memcmp(w->source, first->source, FIDX_SOURCE_BYTES) ||
            (w->groups && memcmp(w->rows, first->rows, (size_t)w->groups * sizeof(*w->rows))))
            return FIDX_INVALID;
        columns[i] = w;
        header_size += (shared ? FX_SHARED_COLUMN + strlen(w->text) +
                        (uint64_t)w->groups * FX_SHARED_LAYOUT : FX_BLOCK_ENTRY) + strlen(w->column);
    }
    if (header_size > FX_BLOCK_HEADER_MAX) return FIDX_INVALID;
    uint32_t size = (uint32_t)header_size;
    qsort(columns, count, sizeof(*columns), compare_columns);
    uint64_t next = size;
    for (size_t i = 0; i < count; ++i) {
        if (i && !strcmp(columns[i - 1]->column, columns[i]->column)) return FIDX_INVALID;
        uint64_t at = shared ? next : (next + 63) & ~UINT64_C(63);
        uint64_t bytes = column_bytes(columns[i], shared);
        if (at > INT64_MAX || bytes > INT64_MAX - at) return FIDX_INVALID;
        next = at + bytes;
    }
    if (sealed && (next > INT64_MAX - FX_CRC || map_size > INT64_MAX - FX_CRC - next))
        return FIDX_INVALID;
    uint8_t *header = calloc(1, size);
    if (!header) return FIDX_NOMEM;
    memcpy(header, shared ? "FIDX" : "FIDB", 4);
    fx_put32(header + 4, shared ? FX_BLOCK_FIDX : map_size ? FX_BLOCK_PAGE_MAP : sealed ? FX_BLOCK_CHECKSUM : 2);
    fx_put32(header + 8, size);
    fx_put32(header + 12, (uint32_t)count);
    memcpy(header + 16, first->source, FIDX_SOURCE_BYTES);
    if (map_size || shared) {
        fx_put64(header + 48, map_size ? next : 0);
        fx_put64(header + 56, map_size);
    }
    uint8_t *entry = header + kPrefix;
    if (shared) {
        fx_put32(header + 64, first->groups);
        fx_put64(header + 72, next + map_size);
        for (uint32_t g = 0; g < first->groups; ++g, entry += 4) fx_put32(entry, first->rows[g]);
    }
    next = size;
    for (size_t i = 0; i < count; ++i) {
        fidx_writer *w = columns[i];
        uint32_t n = (uint32_t)strlen(w->column);
        uint64_t at = shared ? next : (next + 63) & ~UINT64_C(63), bytes = column_bytes(w, shared);
        fx_put64(entry, at);
        fx_put64(entry + 8, bytes);
        if (shared) {
            size_t pipe = strlen(w->text);
            fx_put64(entry + 16, w->seed);
            entry[24] = (uint8_t)n;
            entry[25] = (uint8_t)(n >> 8);
            entry[26] = (uint8_t)pipe;
            entry[27] = (uint8_t)w->hash;
            entry[28] = (uint8_t)w->flags;
            entry[29] = (uint8_t)(w->flags >> 8);
            entry += FX_SHARED_COLUMN;
            memcpy(entry, w->column, n);
            entry += n;
            memcpy(entry, w->text, pipe);
            entry += pipe;
            for (uint32_t g = 0; g < w->groups; ++g, entry += FX_SHARED_LAYOUT) {
                fx_put32(entry, w->layouts[g].buckets);
                fx_put32(entry + 4, w->layouts[g].pages);
                fx_put32(entry + 8, w->layouts[g].filters);
            }
        } else {
            fx_put32(entry + 16, n);
            memcpy(entry + FX_BLOCK_ENTRY, w->column, n);
            entry += FX_BLOCK_ENTRY + n;
        }
        next = at + bytes;
    }
    if (!shared) fx_put32(entry, sealed ? 0 : fx_crc(header, size - FX_CRC));
    char temp[FX_TEMP_BYTES];
    int parent = open_parent(path, slash);
    int fd = parent < 0 ? -1 : create_temp(parent, temp);
    fidx_status status = fd < 0 || !fx_write(fd, header, size, 0) ? FIDX_IO : FIDX_OK;
    entry = header + kPrefix + (shared ? (size_t)first->groups * 4 : 0);
    for (size_t i = 0; i < count && status == FIDX_OK; ++i) {
        fidx_writer *w = columns[i];
        if (shared) {
            uint64_t start = payload_start(w);
            uint64_t at = fx_u64(entry);
            status = copy_extent(w->fd, start, w->position - start, fd, at) &&
                     copy_extent(w->filter_fd, 0, w->filter_bytes, fd, at + w->position - start) ?
                     FIDX_OK : FIDX_IO;
            entry += FX_SHARED_COLUMN + strlen(w->column) + strlen(w->text) +
                     (size_t)w->groups * FX_SHARED_LAYOUT;
        } else {
            status = assemble_column(w, fd, fx_u64(entry));
            entry += FX_BLOCK_ENTRY + fx_u32(entry + 16);
        }
    }
    if (status == FIDX_OK && map_size && !fx_write(fd, map, map_size, next)) status = FIDX_IO;
    if (status == FIDX_OK && sealed && !seal_file(fd, next + map_size)) status = FIDX_IO;
    if (fd >= 0) {
        if (status == FIDX_OK && sync_fd(fd) && renameat(parent, temp, parent, name) == 0) {
            if (!sync_fd(parent)) status = FIDX_IO;
        } else {
            if (status == FIDX_OK) status = FIDX_IO;
            unlinkat(parent, temp, 0);
        }
        close(fd);
    }
    if (parent >= 0) close(parent);
    free(header);
    return status;
}

fidx_status fidx_block_commit(const char *path, fidx_writer *const *writers, size_t count)
{
    return commitBlock(path, writers, count, NULL, 0);
}

fidx_status fidx_block_commit_with_page_map(const char *path, fidx_writer *const *writers,
                                            size_t count, const void *map, size_t map_size)
{
    if (!map || !map_size) return FIDX_INVALID;
    return commitBlock(path, writers, count, map, map_size);
}
