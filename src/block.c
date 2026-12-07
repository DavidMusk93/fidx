#include "v3.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct fx_storage {
    fidx_io io;
    void *context;
    uint64_t size;
    atomic_size_t references;
};

typedef struct {
    int fd;
    size_t size;
    const uint8_t *map;
} file_io;

struct fidx_block {
    fx_storage *storage;
    uint8_t source[FIDX_SOURCE_BYTES];
    uint32_t count;
    uint8_t header[];
};

static const uint8_t *file_view(void *context, uint64_t at, size_t n)
{
    const file_io *file = context;
    (void)n; /* Bounds are checked against the storage extent. */
    return file->map ? file->map + (size_t)at : NULL;
}

static fidx_status file_read(void *context, const fidx_io_range *ranges, size_t count)
{
    const file_io *file = context;
    for (size_t i = 0; i < count; ++i) {
        const fidx_io_range *r = &ranges[i];
        fidx_status status = fx_read(file->fd, r->destination, r->size, r->offset);
        if (status != FIDX_OK) return status;
    }
    return FIDX_OK;
}

static void file_release(void *context)
{
    file_io *file = context;
    if (file->map) munmap((void *)file->map, file->size);
    close(file->fd);
    free(file);
}

static fx_storage *storage_new(uint64_t size, const fidx_io *io, void *context)
{
    fx_storage *s = malloc(sizeof(*s));
    if (!s) return NULL;
    s->io = *io;
    s->context = context;
    s->size = size;
    atomic_init(&s->references, 1);
    return s;
}

fidx_status fx_storage_open(fx_storage **out, const char *path)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return FIDX_IO;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return FIDX_IO;
    }
    file_io *file = calloc(1, sizeof(*file));
    if (!file) {
        close(fd);
        return FIDX_NOMEM;
    }
    file->fd = fd;
    uint64_t size = (uint64_t)st.st_size;
    if (size && size <= SIZE_MAX && size <= PTRDIFF_MAX) {
        file->size = (size_t)size;
        void *map = mmap(NULL, file->size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (map != MAP_FAILED) {
            file->map = map;
            (void)posix_madvise(map, file->size, POSIX_MADV_RANDOM);
        }
    }
    const fidx_io io = {file_view, file_read, file_release};
    *out = storage_new(size, &io, file);
    if (!*out) file_release(file);
    return *out ? FIDX_OK : FIDX_NOMEM;
}

void fx_storage_retain(fx_storage *s)
{
    atomic_fetch_add_explicit(&s->references, 1, memory_order_relaxed);
}

void fx_storage_release(fx_storage *s)
{
    if (atomic_fetch_sub_explicit(&s->references, 1, memory_order_acq_rel) == 1) {
        if (s->io.release) s->io.release(s->context);
        free(s);
    }
}

uint64_t fx_storage_size(const fx_storage *s)
{
    return s->size;
}

const uint8_t *fx_view(const fx_storage *s, uint64_t at, size_t n)
{
    if (!s->io.mmap_view || at > s->size || n > s->size - at) return NULL;
    return s->io.mmap_view(s->context, at, n);
}

fidx_status fx_access(const fx_storage *s, uint64_t at, size_t n,
                      uint8_t *fallback, const uint8_t **view)
{
    if (at > s->size || n > s->size - at) return FIDX_CORRUPT;
    *view = fx_view(s, at, n);
    if (*view) return FIDX_OK;
    if (!s->io.read_ranges) return FIDX_IO;
    fidx_io_range range = {at, n, fallback};
    fidx_status status = s->io.read_ranges(s->context, &range, 1);
    if (status == FIDX_OK) *view = fallback;
    return status;
}

fidx_status fx_copy(const fx_storage *s, uint64_t at, size_t n, void *to)
{
    const uint8_t *p;
    fidx_status status = fx_access(s, at, n, to, &p);
    if (status == FIDX_OK && p != to) memcpy(to, p, n);
    return status;
}

fidx_status fx_storage_verify(const fx_storage *s)
{
    uint8_t head[20], tail[FX_CRC], tmp[64 * 1024];
    fidx_status status = fx_copy(s, 0, sizeof(head), head);
    if (status != FIDX_OK) return status;
    uint32_t version = fx_u32(head + 4);
    if ((!memcmp(head, "FIDX", 4) && version == FX_BLOCK_FIDX) ||
        (!memcmp(head, "FIDB", 4) && version == FX_BLOCK_SHARED)) {
        uint8_t prefix[FX_SHARED_PREFIX];
        if (s->size < FX_SHARED_PREFIX + FX_CRC) return FIDX_CORRUPT;
        status = fx_copy(s, 0, sizeof(prefix), prefix);
        if (status != FIDX_OK) return status;
        if (fx_u64(prefix + 72) != s->size - FX_CRC) return FIDX_CORRUPT;
    } else if (!memcmp(head, "FIDX", 4)) {
        if (head[4] >= FX_V1 && head[4] <= FX_V4)
            return fx_u64(head + 12) == s->size ? FIDX_UNAVAILABLE : FIDX_CORRUPT;
        if (!fx_sealed(head[4]) || s->size < FX_HEADER + FX_CRC ||
            fx_u64(head + 12) != s->size - FX_CRC) return FIDX_CORRUPT;
    } else if (!memcmp(head, "FIDB", 4)) {
        if (version == 1 || version == 2) {
            uint32_t n = fx_u32(head + 8);
            if (n < FX_BLOCK_PREFIX + FX_CRC || n > FX_BLOCK_HEADER_MAX || n > s->size)
                return FIDX_CORRUPT;
            uint8_t *header = malloc(n);
            if (!header) return FIDX_NOMEM;
            status = fx_copy(s, 0, n, header);
            if (status == FIDX_OK)
                status = fx_crc(header, n - FX_CRC) == fx_u32(header + n - FX_CRC) ?
                         FIDX_UNAVAILABLE : FIDX_CORRUPT;
            free(header);
            return status;
        }
        if (version < FX_BLOCK_CHECKSUM || version > FX_BLOCK_PAGE_MAP ||
            s->size < (version == FX_BLOCK_PAGE_MAP ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX) + FX_CRC)
            return FIDX_CORRUPT;
    } else return FIDX_CORRUPT;
    uint64_t end = s->size - FX_CRC;
    status = fx_copy(s, end, sizeof(tail), tail);
    if (status != FIDX_OK) return status;
    uint32_t crc = 0;
    for (uint64_t at = 0; at < end;) {
        size_t n = end - at < sizeof(tmp) ? (size_t)(end - at) : sizeof(tmp);
        const uint8_t *bytes;
        status = fx_access(s, at, n, tmp, &bytes);
        if (status != FIDX_OK) return status;
        crc = fx_crc32c(crc, bytes, n);
        at += n;
    }
    return crc == fx_u32(tail) ? FIDX_OK : FIDX_CORRUPT;
}

fidx_status fidx_verify_file(const char *path)
{
    if (!path) return FIDX_INVALID;
    fx_storage *s;
    fidx_status status = fx_storage_open(&s, path);
    if (status != FIDX_OK) return status;
    status = fx_storage_verify(s);
    fx_storage_release(s);
    return status;
}

fidx_status fx_read_ranges(const fx_storage *s, const fidx_io_range *ranges, size_t count)
{
    if (!count) return FIDX_OK;
    if (!s->io.read_ranges) return FIDX_IO;
    for (size_t i = 0; i < count; ++i)
        if (ranges[i].offset > s->size || ranges[i].size > s->size - ranges[i].offset)
            return FIDX_CORRUPT;
    return s->io.read_ranges(s->context, ranges, count);
}

static fidx_status check_padding(const fx_storage *s, uint64_t at, uint64_t aligned)
{
    uint8_t pad[64];
    size_t n = (size_t)(aligned - at);
    if (!n) return FIDX_OK;
    const uint8_t *view;
    fidx_status status = fx_access(s, at, n, pad, &view);
    if (status != FIDX_OK) return status;
    for (size_t i = 0; i < n; ++i)
        if (view[i]) return FIDX_CORRUPT;
    return FIDX_OK;
}

static fidx_status check_envelope(const fidx_block *block, const uint8_t *prefix, uint32_t n)
{
    const uint8_t *header = block->header, *end = header + n - FX_CRC;
    uint32_t version = fx_u32(prefix + 4);
    bool sealed = version >= FX_BLOCK_CHECKSUM;
    if (memcmp(header, prefix, FX_BLOCK_PREFIX) ||
        (sealed ? fx_u32(end) != 0 : fx_crc(header, n - FX_CRC) != fx_u32(end)))
        return FIDX_CORRUPT;
    if (memcmp(header + 16, block->source, FIDX_SOURCE_BYTES)) return FIDX_MISMATCH;
    const uint8_t *p = header + (version == FX_BLOCK_PAGE_MAP ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX);
    const uint8_t *previous = NULL;
    uint32_t previous_len = 0;
    uint64_t next = n, size = block->storage->size - (sealed ? FX_CRC : 0);
    bool aligned = version != 1;
    for (uint32_t i = 0; i < block->count; ++i) {
        if ((size_t)(end - p) < FX_BLOCK_ENTRY) return FIDX_CORRUPT;
        uint64_t at = fx_u64(p), bytes = fx_u64(p + 8);
        uint32_t len = fx_u32(p + 16);
        p += FX_BLOCK_ENTRY;
        uint64_t pad = aligned ? (UINT64_C(0) - next) & 63 : 0;
        if (!len || len > FX_COLUMN_MAX || len > (size_t)(end - p) ||
            memchr(p, 0, len) || pad > size - next || at != next + pad ||
            bytes < FX_HEADER || bytes > size - at) return FIDX_CORRUPT;
        if (previous) {
            int cmp = memcmp(previous, p, previous_len < len ? previous_len : len);
            if (cmp > 0 || (!cmp && previous_len >= len)) return FIDX_CORRUPT;
        }
        fidx_status status = check_padding(block->storage, next, at);
        if (status != FIDX_OK) return status;
        previous = p;
        previous_len = len;
        p += len;
        next = at + bytes;
    }
    if (version == FX_BLOCK_PAGE_MAP) {
        const uint64_t kMapSize = fx_u64(header + 56);
        if (!kMapSize || kMapSize > SIZE_MAX || fx_u64(header + 48) != next ||
            kMapSize != size - next) return FIDX_CORRUPT;
        next += kMapSize;
    }
    return p == end && next == size ? FIDX_OK : FIDX_CORRUPT;
}

static fidx_status check_shared(const fidx_block *b, const uint8_t *prefix, uint32_t n)
{
    const uint8_t *h = b->header, *end = h + n;
    uint64_t size = b->storage->size - FX_CRC;
    uint32_t groups = fx_u32(h + 64);
    if (memcmp(h, prefix, FX_BLOCK_PREFIX) || fx_u32(h + 68) ||
        fx_u64(h + 72) != size || groups > FIDX_MAX_GROUPS ||
        (uint64_t)FX_SHARED_PREFIX + (uint64_t)groups * 4 > n) return FIDX_CORRUPT;
    if (memcmp(h + 16, b->source, FIDX_SOURCE_BYTES)) return FIDX_MISMATCH;
    const uint8_t *rows = h + FX_SHARED_PREFIX, *p = rows + (size_t)groups * 4;
    for (uint32_t g = 0; g < groups; ++g)
        if (fx_u32(rows + (size_t)g * 4) > FIDX_MAX_ROWS) return FIDX_CORRUPT;
    const uint8_t *previous = NULL;
    size_t previous_len = 0;
    uint64_t next = n;
    for (uint32_t i = 0; i < b->count; ++i) {
        if ((size_t)(end - p) < FX_SHARED_COLUMN) return FIDX_CORRUPT;
        size_t name_len = (size_t)p[24] | (size_t)p[25] << 8, pipe_len = p[26];
        uint16_t flags = (uint16_t)((unsigned)p[28] | (unsigned)p[29] << 8);
        uint64_t length = fx_u64(p + 8), extent = FX_SHARED_COLUMN + name_len + pipe_len +
                          (uint64_t)groups * FX_SHARED_LAYOUT;
        if (!name_len || name_len > FX_COLUMN_MAX || !pipe_len || pipe_len > FX_PIPE_MAX ||
            !fx_valid_hash(p[27]) || (flags & ~FX_LAYOUT_FLAGS) || p[30] || p[31] ||
            extent > (size_t)(end - p) || fx_u64(p) != next ||
            length > size - next) return FIDX_CORRUPT;
        const uint8_t *name = p + FX_SHARED_COLUMN, *pipe = name + name_len;
        if (memchr(name, 0, name_len) || memchr(pipe, 0, pipe_len)) return FIDX_CORRUPT;
        if (previous) {
            int cmp = memcmp(previous, name, previous_len < name_len ? previous_len : name_len);
            if (cmp > 0 || (!cmp && previous_len >= name_len)) return FIDX_CORRUPT;
        }
        char text[FX_PIPE_MAX + 1];
        memcpy(text, pipe, pipe_len);
        text[pipe_len] = 0;
        fx_pipeline pipeline;
        if (!fx_parse(text, &pipeline)) return FIDX_CORRUPT;
        uint64_t payload = 0;
        const uint8_t *layout = pipe + pipe_len;
        for (uint32_t g = 0; g < groups; ++g, layout += FX_SHARED_LAYOUT) {
            fx3_layout l = {fx_u32(layout), fx_u32(layout + 4), fx_u32(layout + 8)};
            if (!fx3_valid_layout(l, fx_u32(rows + (size_t)g * 4), FX_V6)) return FIDX_CORRUPT;
            payload += fx_tier_size_ex(FX_V6, flags, FX_DIRECTORY, l.buckets) +
                       (uint64_t)l.pages * FX3_PAGE +
                       fx_tier_size_ex(FX_V6, flags, FX_FILTER, l.filters);
        }
        if (payload != length) return FIDX_CORRUPT;
        previous = name;
        previous_len = name_len;
        next += length;
        p += (size_t)extent;
    }
    uint64_t map = fx_u64(h + 48), length = fx_u64(h + 56);
    if (length ? map != next || length != size - next : map != 0 || next != size)
        return FIDX_CORRUPT;
    return p == end ? FIDX_OK : FIDX_CORRUPT;
}

fidx_status fx_block_open(fidx_block **out, fx_storage *s, const uint8_t *source, uint64_t *bytes)
{
    uint8_t prefix[FX_BLOCK_PREFIX];
    *bytes += sizeof(prefix);
    fidx_status status = fx_copy(s, 0, sizeof(prefix), prefix);
    if (status != FIDX_OK) return status;
    uint32_t version = fx_u32(prefix + 4), n = fx_u32(prefix + 8), count = fx_u32(prefix + 12);
    bool shared = fx_shared_block(version);
    const uint32_t kPrefix = shared ? FX_SHARED_PREFIX : version == FX_BLOCK_PAGE_MAP ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX;
    bool format = (!memcmp(prefix, "FIDX", 4) && version == FX_BLOCK_FIDX) ||
                  (!memcmp(prefix, "FIDB", 4) && version >= 1 && version <= FX_BLOCK_SHARED);
    if (!format ||
        !count || count > FX_BLOCK_COLUMNS ||
        n < kPrefix + (shared ? 0u : FX_CRC) + count * (shared ? FX_SHARED_COLUMN + 2u : FX_BLOCK_ENTRY + 1u) ||
        n > FX_BLOCK_HEADER_MAX ||
        n + (version >= FX_BLOCK_CHECKSUM ? FX_CRC : 0) > s->size) return FIDX_CORRUPT;
    fidx_block *b = malloc(sizeof(*b) + n);
    if (!b) return FIDX_NOMEM;
    b->storage = s;
    b->count = count;
    memcpy(b->source, source, sizeof(b->source));
    *bytes += n;
    status = fx_copy(s, 0, n, b->header);
    if (status == FIDX_OK) status = shared ? check_shared(b, prefix, n) : check_envelope(b, prefix, n);
    if (status == FIDX_OK) {
        fx_storage_retain(s);
        *out = b;
    } else free(b);
    return status;
}

fidx_status fidx_block_open(fidx_block **out, const char *path, const uint8_t source[FIDX_SOURCE_BYTES])
{
    return fidx_block_open_ex(out, path, source, FIDX_OPEN_FAST);
}

fidx_status fidx_block_open_ex(fidx_block **out, const char *path, const uint8_t *source,
                              fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !source || (flags != FIDX_OPEN_FAST && flags != FIDX_OPEN_VERIFY))
        return FIDX_INVALID;
    fx_storage *s;
    fidx_status status = fx_storage_open(&s, path);
    if (status != FIDX_OK) return status;
    uint64_t bytes = 0;
    if (flags == FIDX_OPEN_VERIFY) status = fx_storage_verify(s);
    if (status == FIDX_OK) status = fx_block_open(out, s, source, &bytes);
    fx_storage_release(s);
    return status;
}

fidx_status fidx_block_open_io(fidx_block **out, uint64_t size, const fidx_io *io, void *context,
                              const uint8_t source[FIDX_SOURCE_BYTES])
{
    return fidx_block_open_io_ex(out, size, io, context, source, FIDX_OPEN_FAST);
}

fidx_status fidx_block_open_io_ex(fidx_block **out, uint64_t size, const fidx_io *io, void *context,
                                 const uint8_t *source, fidx_open_flags flags)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!io || !source || (!io->mmap_view && !io->read_ranges)) return FIDX_INVALID;
    fx_storage *s = storage_new(size, io, context);
    if (!s) {
        if (io->release) io->release(context);
        return FIDX_NOMEM;
    }
    uint64_t bytes = 0;
    fidx_status status = flags == FIDX_OPEN_VERIFY ? fx_storage_verify(s) :
                         flags == FIDX_OPEN_FAST ? FIDX_OK : FIDX_INVALID;
    if (status == FIDX_OK) status = fx_block_open(out, s, source, &bytes);
    fx_storage_release(s);
    return status;
}

fidx_status fx_block_column(const fidx_block *b, const char *column, fidx_reader **out, uint64_t bytes)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!b || !column || !*column) return FIDX_INVALID;
    size_t wanted = strlen(column);
    const uint32_t kVersion = fx_u32(b->header + 4);
    if (fx_shared_block(kVersion)) {
        uint32_t groups = fx_u32(b->header + 64);
        const uint8_t *rows = b->header + FX_SHARED_PREFIX;
        const uint8_t *record = rows + (size_t)groups * 4;
        for (uint32_t i = 0; i < b->count; ++i) {
            size_t len = (size_t)record[24] | (size_t)record[25] << 8;
            if (wanted == len && !memcmp(record + FX_SHARED_COLUMN, column, len))
                return fx_reader_shared(out, b->storage, b->source, column, record, rows, groups, bytes);
            record += FX_SHARED_COLUMN + len + record[26] + (size_t)groups * FX_SHARED_LAYOUT;
        }
        return FIDX_MISMATCH;
    }
    const uint8_t *p = b->header + (kVersion == FX_BLOCK_PAGE_MAP ? FX_BLOCK_MAP_PREFIX : FX_BLOCK_PREFIX);
    for (uint32_t i = 0; i < b->count; ++i) {
        uint32_t len = fx_u32(p + 16);
        const uint8_t *name = p + FX_BLOCK_ENTRY;
        if (wanted == len && !memcmp(name, column, len))
            return fx_reader_open(out, b->storage, fx_u64(p), fx_u64(p + 8),
                                  b->source, column, bytes,
                                  kVersion >= FX_BLOCK_CHECKSUM);
        p = name + len;
    }
    return FIDX_MISMATCH;
}

fidx_status fidx_block_column(const fidx_block *b, const char *column, fidx_reader **out)
{
    return fx_block_column(b, column, out, 0);
}

void fidx_block_close(fidx_block *b)
{
    if (!b) return;
    fx_storage_release(b->storage);
    free(b);
}

fidx_status fidx_block_page_map(const fidx_block *b, const uint8_t **map, size_t *map_size)
{
    if (!map || !map_size) return FIDX_INVALID;
    *map = NULL;
    *map_size = 0;
    if (!b) return FIDX_INVALID;
    uint32_t version = fx_u32(b->header + 4);
    if ((version != FX_BLOCK_PAGE_MAP && !fx_shared_block(version)) || !fx_u64(b->header + 56))
        return FIDX_UNAVAILABLE;
    const size_t kSize = (size_t)fx_u64(b->header + 56);
    *map = fx_view(b->storage, fx_u64(b->header + 48), kSize);
    if (!*map) return FIDX_UNAVAILABLE;
    *map_size = kSize;
    return FIDX_OK;
}
