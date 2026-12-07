#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { FX_TEMP_BYTES = sizeof(".fidx.tmp.") + 32 };

struct fidx_writer {
    int fd, parent;
    char *name, temp[FX_TEMP_BYTES];
    uint8_t source[FIDX_SOURCE_BYTES];
    char *column, *text;
    fx_pipeline pipeline;
    fidx_hash hash;
    uint8_t version;
    uint64_t seed, position;
    uint32_t groups, next, seen, identity;
    uint32_t *rows, *sizes;
    uint32_t *counts, *row_slots;
    fidx_group_stats stats;
    bool active, poisoned, published;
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
        fd = openat(parent, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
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
    if (w->parent >= 0) close(w->parent);
    free(w->name);
    free(w->column);
    free(w->text);
    free(w->rows);
    free(w->sizes);
    free(w->counts);
    free(w->row_slots);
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
    *out = w;
    return FIDX_OK;
}

fidx_status fidx_writer_set_bitmap_mode(fidx_writer *w, fidx_bitmap_mode mode)
{
    if (!healthy(w) || w->active || w->next ||
        (mode != FIDX_BITMAP_AUTO && mode != FIDX_BITMAP_RAW)) return FIDX_INVALID;
    w->version = mode == FIDX_BITMAP_RAW ? FX_V1 : FX_V2;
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

fidx_status fidx_writer_begin(fidx_writer *w)
{
    if (!healthy(w) || w->active || w->next == w->groups ||
        w->rows[w->next] < FIDX_MIN_ROWS) return FIDX_INVALID;
    uint32_t rows = w->rows[w->next];
    w->counts = calloc(fx_slots(rows), sizeof(*w->counts));
    w->row_slots = malloc((size_t)rows * sizeof(*w->row_slots));
    if (!w->counts || !w->row_slots) {
        w->poisoned = true;
        return FIDX_NOMEM;
    }
    w->seen = 0;
    w->active = true;
    return FIDX_OK;
}

static void add(fidx_writer *w, const void *key, size_t size, uint32_t slots)
{
    uint32_t slot = key ? (uint32_t)(fx_hash(key, size, w->pipeline, w->hash, w->seed) % slots)
                        : UINT32_MAX;
    w->row_slots[w->seen++] = slot;
    if (key) ++w->counts[slot];
}

fidx_status fidx_writer_add(fidx_writer *w, const void *key, size_t size)
{
    if (!healthy(w) || !w->active || w->seen == w->rows[w->next] || (!key && size))
        return FIDX_INVALID;
    add(w, key, size, fx_slots(w->rows[w->next]));
    return FIDX_OK;
}

static int64_t get_offset(const uint8_t *offsets, size_t i, unsigned width)
{
    if (width == 4) {
        int32_t value;
        memcpy(&value, offsets + i * width, sizeof(value));
        return value;
    }
    int64_t value;
    memcpy(&value, offsets + i * width, sizeof(value));
    return value;
}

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
    uint32_t slots = fx_slots(w->rows[w->next]);
    int64_t previous = get_offset(offsets, start, width);
    if (previous < 0 || (uint64_t)previous > size) return FIDX_INVALID;
    for (size_t i = start; i < (size_t)end; ++i) {
        int64_t next = get_offset(offsets, i + 1, width);
        if (next < previous || (uint64_t)next > size) {
            w->poisoned = true;
            return FIDX_INVALID;
        }
        bool is_valid = !valid || (valid[i / 8] & (1u << (i % 8)));
        add(w, is_valid ? bytes + (size_t)previous : NULL, (size_t)(next - previous), slots);
        previous = next;
    }
    return FIDX_OK;
}

/* Counted buckets turn row-order input into contiguous sorted postings.
 * Do not give omitted buckets storage in the row-ID array. */
static bool encode_group(fidx_writer *w, fx_buf *out)
{
    uint32_t rows = w->rows[w->next], slots = fx_slots(rows), retained = 0, occupied = 0;
    uint32_t *cursor = malloc((size_t)slots * sizeof(*cursor));
    uint32_t *ids = NULL;
    fx_buf offsets = {0}, posts = {0}, checkpoints = {0};
    bool ok = false;
    if (!cursor) goto done;
    fidx_group_stats stats = {0};
    uint32_t cards[FX_ROAR_MAX] = {0};
    for (uint32_t s = 0; s < slots; ++s) {
        uint32_t count = w->counts[s];
        cursor[s] = retained;
        occupied += count != 0;
        cards[s >> FX_ROAR_SHIFT] += count != 0;
        if (count > stats.largest_slot) stats.largest_slot = count;
        if (fx_omit(count, rows)) {
            ++stats.omitted_slots;
            stats.omitted_rows += count;
        } else {
            retained += count;
        }
    }
    if (retained) {
        ids = malloc((size_t)retained * sizeof(*ids));
        if (!ids) goto done;
        for (uint32_t r = 0; r < rows; ++r) {
            uint32_t slot = w->row_slots[r];
            if (slot != UINT32_MAX && !fx_omit(w->counts[slot], rows)) ids[cursor[slot]++] = r;
        }
    }
    uint32_t blocks = fx_ceil(slots, FX_ROAR_SPAN);
    size_t raw_size = fx_bitmap_bytes(slots), roar_size = fx_roar_size(cards, blocks);
    bool roaring = w->version == FX_V2 && roar_size < raw_size;
    size_t fixed = FX_GROUP_HEADER + (roaring ? roar_size : raw_size);
    if (!fx_grow(out, fixed)) goto done;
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
        uint32_t offset = (uint32_t)posts.n;
        if (!fx_var(&offsets, offset - previous_offset)) goto done;
        if (ordinal % FX_STRIDE == 0) {
            uint8_t entry[8];
            fx_put32(entry, (uint32_t)offsets.n);
            fx_put32(entry + 4, offset);
            if (!fx_append(&checkpoints, entry, sizeof(entry))) goto done;
        }
        ++ordinal;
        previous_offset = offset;
        if (!fx_var(&posts, count)) goto done;
        if (fx_omit(count, rows)) continue;
        uint32_t previous_row = 0;
        for (uint32_t i = cursor[s] - count; i < cursor[s]; ++i) {
            if (!fx_var(&posts, ids[i] - previous_row)) goto done;
            previous_row = ids[i];
        }
    }
    fx_put32(out->p, occupied);
    fx_put32(out->p + 4, (uint32_t)offsets.n);
    fx_put32(out->p + 8, (uint32_t)posts.n);
    fx_put32(out->p + 12, w->next | (roaring ? (uint32_t)FX_GROUP_ROARING << FX_GROUP_TAG_SHIFT : 0));
    if (!fx_append(out, offsets.p, offsets.n) ||
        !fx_append(out, checkpoints.p, checkpoints.n) ||
        !fx_append(out, posts.p, posts.n)) goto done;
    uint8_t crc[FX_CRC];
    fx_put32(crc, fx_crc_extend(fx_version_identity(w->identity, w->version), out->p, out->n));
    ok = fx_append(out, crc, sizeof(crc));
    if (ok) {
        stats.occupied_slots = occupied;
        w->stats = stats;
    }
done:
    free(cursor);
    free(ids);
    free(offsets.p);
    free(posts.p);
    free(checkpoints.p);
    return ok;
}

fidx_status fidx_writer_end(fidx_writer *w)
{
    if (!healthy(w) || !w->active || w->seen != w->rows[w->next]) return FIDX_INVALID;
    fx_buf group = {0};
    fidx_status status = FIDX_OK;
    if (!encode_group(w, &group)) status = FIDX_NOMEM;
    else if (!fx_write(w->fd, group.p, group.n, w->position)) status = FIDX_IO;
    if (status == FIDX_OK) {
        w->sizes[w->next++] = (uint32_t)group.n;
        w->position += group.n;
    } else {
        w->poisoned = true;
    }
    free(group.p);
    free(w->counts);
    free(w->row_slots);
    w->counts = NULL;
    w->row_slots = NULL;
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

fidx_status fidx_writer_commit(fidx_writer *w)
{
    if (!healthy(w) || w->active || w->next != w->groups) return FIDX_INVALID;
    size_t column = strlen(w->column), pipe = strlen(w->text);
    size_t size = fx_header_size(w->groups, column, pipe);
    uint8_t *header = calloc(1, size);
    if (!header) return FIDX_NOMEM;
    memcpy(header, "FIDX", 4);
    header[4] = w->version;
    fx_put32(header + 8, (uint32_t)size);
    fx_put64(header + 12, w->position);
    fx_put32(header + 20, w->groups);
    header[24] = (uint8_t)w->hash;
    header[25] = w->version == FX_V1 ? FX_REP_RAW : FX_REP_TAGGED;
    fx_put64(header + 28, w->seed);
    memcpy(header + 36, w->source, FIDX_SOURCE_BYTES);
    fx_put32(header + 68, (uint32_t)column);
    /* Pipeline length follows the column bytes, after the 72-byte prefix. */
    memcpy(header + FX_HEADER, w->column, column);
    fx_put32(header + FX_HEADER + column, (uint32_t)pipe);
    memcpy(header + FX_HEADER + column + 4, w->text, pipe);
    uint8_t *p = header + FX_HEADER + column + 4 + pipe;
    for (uint32_t g = 0; g < w->groups; ++g, p += 4) fx_put32(p, w->rows[g]);
    for (uint32_t g = 0; g < w->groups; ++g) {
        uint32_t value = w->sizes[g];
        while (value >= 128) {
            *p++ = (uint8_t)((value & 127) | 128);
            value >>= 7;
        }
        *p++ = (uint8_t)value;
    }
    fx_put32(header + size - FX_CRC, fx_crc(header, size - FX_CRC));
    bool written = fx_write(w->fd, header, size, 0) && sync_fd(w->fd);
    free(header);
    if (!written) return FIDX_IO;
    if (renameat(w->parent, w->temp, w->parent, w->name) == 0) w->published = true;
    return w->published && sync_fd(w->parent) ? FIDX_OK : FIDX_IO;
}
