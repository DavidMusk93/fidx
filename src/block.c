#include "internal.h"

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
    if (memcmp(header, prefix, FX_BLOCK_PREFIX) || fx_crc(header, n - FX_CRC) != fx_u32(end))
        return FIDX_CORRUPT;
    if (memcmp(header + 16, block->source, FIDX_SOURCE_BYTES)) return FIDX_MISMATCH;
    const uint8_t *p = header + FX_BLOCK_PREFIX, *previous = NULL;
    uint32_t previous_len = 0;
    uint64_t next = n, size = block->storage->size;
    bool aligned = fx_u32(prefix + 4) == 2;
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
    return p == end && next == size ? FIDX_OK : FIDX_CORRUPT;
}

fidx_status fx_block_open(fidx_block **out, fx_storage *s, const uint8_t *source, uint64_t *bytes)
{
    uint8_t prefix[FX_BLOCK_PREFIX];
    *bytes += sizeof(prefix);
    fidx_status status = fx_copy(s, 0, sizeof(prefix), prefix);
    if (status != FIDX_OK) return status;
    uint32_t version = fx_u32(prefix + 4), n = fx_u32(prefix + 8), count = fx_u32(prefix + 12);
    if (memcmp(prefix, "FIDB", 4) || (version != 1 && version != 2) ||
        !count || count > FX_BLOCK_COLUMNS ||
        n < FX_BLOCK_PREFIX + FX_CRC + count * (FX_BLOCK_ENTRY + 1) ||
        n > FX_BLOCK_HEADER_MAX || n > s->size) return FIDX_CORRUPT;
    fidx_block *b = malloc(sizeof(*b) + n);
    if (!b) return FIDX_NOMEM;
    b->storage = s;
    b->count = count;
    memcpy(b->source, source, sizeof(b->source));
    *bytes += n;
    status = fx_copy(s, 0, n, b->header);
    if (status == FIDX_OK) status = check_envelope(b, prefix, n);
    if (status == FIDX_OK) {
        fx_storage_retain(s);
        *out = b;
    } else free(b);
    return status;
}

fidx_status fidx_block_open(fidx_block **out, const char *path, const uint8_t source[FIDX_SOURCE_BYTES])
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!path || !source) return FIDX_INVALID;
    fx_storage *s;
    fidx_status status = fx_storage_open(&s, path);
    if (status != FIDX_OK) return status;
    uint64_t bytes = 0;
    status = fx_block_open(out, s, source, &bytes);
    fx_storage_release(s);
    return status;
}

fidx_status fidx_block_open_io(fidx_block **out, uint64_t size, const fidx_io *io, void *context,
                              const uint8_t source[FIDX_SOURCE_BYTES])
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
    fidx_status status = fx_block_open(out, s, source, &bytes);
    fx_storage_release(s);
    return status;
}

fidx_status fx_block_column(const fidx_block *b, const char *column, fidx_reader **out, uint64_t bytes)
{
    if (!out) return FIDX_INVALID;
    *out = NULL;
    if (!b || !column || !*column) return FIDX_INVALID;
    size_t wanted = strlen(column);
    const uint8_t *p = b->header + FX_BLOCK_PREFIX;
    for (uint32_t i = 0; i < b->count; ++i) {
        uint32_t len = fx_u32(p + 16);
        const uint8_t *name = p + FX_BLOCK_ENTRY;
        if (wanted == len && !memcmp(name, column, len))
            return fx_reader_open(out, b->storage, fx_u64(p), fx_u64(p + 8),
                                  b->source, column, bytes);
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
