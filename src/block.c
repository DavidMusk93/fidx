#include "internal.h"

#include <stdlib.h>
#include <string.h>

fidx_status fx_block_member(int fd, uint64_t file_size, const uint8_t *prefix,
                            const uint8_t source[FIDX_SOURCE_BYTES], const char *column,
                            uint64_t *start, uint64_t *size, uint64_t *bytes_read)
{
    uint32_t header_size = fx_u32(prefix + 8), count = fx_u32(prefix + 12);
    if (fx_u32(prefix + 4) != 1 || !count || count > FX_BLOCK_COLUMNS ||
        header_size < FX_BLOCK_PREFIX + FX_CRC + count * (FX_BLOCK_ENTRY + 1) ||
        header_size > FX_BLOCK_HEADER_MAX || header_size > file_size)
        return FIDX_CORRUPT;
    uint8_t *header = malloc(header_size);
    if (!header) return FIDX_NOMEM;
    *bytes_read += header_size;
    fidx_status status = fx_read(fd, header, header_size, 0);
    if (status != FIDX_OK) goto done;
    status = FIDX_CORRUPT;
    const uint8_t *end = header + header_size - FX_CRC;
    if (memcmp(header, prefix, FX_BLOCK_PREFIX) || fx_crc(header, header_size - FX_CRC) != fx_u32(end))
        goto done;
    if (memcmp(header + 16, source, FIDX_SOURCE_BYTES)) {
        status = FIDX_MISMATCH;
        goto done;
    }
    const uint8_t *p = header + FX_BLOCK_PREFIX, *previous = NULL;
    uint32_t previous_len = 0;
    size_t wanted = strlen(column);
    uint64_t next = header_size;
    *size = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if ((size_t)(end - p) < FX_BLOCK_ENTRY) goto done;
        uint64_t at = fx_u64(p), n = fx_u64(p + 8);
        uint32_t name_len = fx_u32(p + 16);
        p += FX_BLOCK_ENTRY;
        if (!name_len || name_len > FX_COLUMN_MAX || name_len > (size_t)(end - p) ||
            memchr(p, 0, name_len) || at != next || n < FX_HEADER || n > file_size - next)
            goto done;
        if (previous) {
            int cmp = memcmp(previous, p, previous_len < name_len ? previous_len : name_len);
            if (cmp > 0 || (!cmp && previous_len >= name_len)) goto done;
        }
        if (wanted == name_len && !memcmp(p, column, name_len)) {
            *start = at;
            *size = n;
        }
        previous = p;
        previous_len = name_len;
        p += name_len;
        next += n;
    }
    if (p == end && next == file_size)
        status = *size ? FIDX_OK : FIDX_MISMATCH;
done:
    free(header);
    return status;
}
