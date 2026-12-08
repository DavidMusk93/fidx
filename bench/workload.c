#include "workload.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *const bw_names[BW_COLS] = {
    "domain", "url_uri", "url_path", "client_real_ip", "log_id", "device_id"
};
const char *const bw_pipes[BW_COLS] = {
    "h(r)", "h(sub(r,0,19))", "h(sub(r,0,19))", "h(sub(r,-8,8))",
    "h(sub(r,-8,8))", "h(sub(r,-8,8))"
};

int bw_read(FILE *file, void *data, size_t size)
{
    return !size || fread(data, 1, size, file) == size;
}

int bw_u32(FILE *file, uint32_t *value)
{
    uint8_t p[4];
    if (!bw_read(file, p, sizeof(p))) return 0;
    *value = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    return 1;
}

void bw_free(bw_workload *work)
{
    if (work->queries)
        for (uint32_t q = 0; q < work->query_count; ++q)
            for (unsigned t = 0; t < BW_COLS; ++t) free(work->queries[q].terms[t].key);
    free(work->queries);
    free(work->rows);
    *work = (bw_workload){0};
}

int bw_load(const char *path, bw_workload *work)
{
    *work = (bw_workload){0};
    FILE *file = fopen(path, "rb");
    if (!file) return 0;
    char magic[4];
    int ok = bw_read(file, magic, sizeof(magic)) &&
             (!memcmp(magic, "FBW1", 4) || !memcmp(magic, "FBW2", 4)) &&
             bw_read(file, work->source, sizeof(work->source)) &&
             bw_u32(file, &work->groups) && work->groups && work->groups <= FIDX_MAX_GROUPS &&
             bw_u32(file, &work->query_count) && work->query_count <= BW_MAX_QUERIES;
    if (ok) {
        work->columns = 4;
        if (!memcmp(magic, "FBW2", 4))
            ok = bw_u32(file, &work->columns) && work->columns == BW_COLS;
    }
    if (ok) {
        work->rows = calloc(work->groups, sizeof(*work->rows));
        work->queries = calloc(work->query_count ? work->query_count : 1, sizeof(*work->queries));
        ok = work->rows && work->queries;
    }
    for (uint32_t g = 0; ok && g < work->groups; ++g)
        ok = bw_u32(file, &work->rows[g]) && work->rows[g] <= FIDX_MAX_ROWS;
    for (uint32_t q = 0; ok && q < work->query_count; ++q) {
        bw_query *query = &work->queries[q];
        ok = bw_u32(file, &query->hits) && bw_u32(file, &query->count) &&
             query->count && query->count <= work->columns;
        unsigned seen = 0;
        for (uint32_t t = 0; ok && t < query->count; ++t) {
            bw_term *term = &query->terms[t];
            ok = bw_u32(file, &term->column) && term->column < work->columns &&
                 !(seen & (1u << term->column)) && bw_u32(file, &term->predicate) &&
                 (term->predicate == FIDX_EQ || term->predicate == FIDX_PREFIX) &&
                 bw_u32(file, &term->size) && term->size <= BW_MAX_KEY;
            if (!ok) break;
            seen |= 1u << term->column;
            term->key = malloc((size_t)term->size + 1);
            ok = term->key && bw_read(file, term->key, term->size);
        }
    }
    ok = ok && fgetc(file) == EOF && !ferror(file);
    if (fclose(file)) ok = 0;
    if (!ok) bw_free(work);
    return ok;
}

char *bw_path(const char *dir, const char *name, const char *suffix)
{
    size_t n = strlen(dir) + strlen(name) + strlen(suffix) + 2;
    char *path = malloc(n);
    if (path) snprintf(path, n, "%s/%s%s", dir, name, suffix);
    return path;
}

int bw_evict(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    int status = posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    return close(fd) == 0 && status == 0;
}
