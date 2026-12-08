#include "workload.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void u32(FILE *file, uint32_t value)
{
    uint8_t bytes[4];
    for (unsigned i = 0; i < 4; ++i) bytes[i] = (uint8_t)(value >> (8 * i));
    if (fwrite(bytes, 1, 4, file) != 4) abort();
}

static void verify(const char *magic, uint32_t columns, uint32_t column,
                   uint32_t terms, int trailing, int accepted)
{
    FILE *file = tmpfile();
    if (!file) abort();
    uint8_t identity[FIDX_SOURCE_BYTES] = {0};
    if (fwrite(magic, 1, 4, file) != 4 ||
        fwrite(identity, 1, sizeof(identity), file) != sizeof(identity)) abort();
    u32(file, 1);
    u32(file, 1);
    if (!memcmp(magic, "FBW2", 4)) u32(file, columns);
    u32(file, 2048);
    u32(file, 0);
    u32(file, terms);
    for (uint32_t i = 0; i < terms; ++i) {
        u32(file, column);
        u32(file, FIDX_EQ);
        u32(file, 8);
        if (fwrite("12345678", 1, 8, file) != 8) abort();
    }
    if (trailing) fputc('x', file);
    if (fflush(file)) abort();
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fileno(file));
    bw_workload work;
    if (bw_load(path, &work) != accepted) abort();
    if (accepted && (work.columns != columns || work.query_count != 1 ||
                     work.queries[0].terms[0].column != column)) abort();
    if (!accepted && (work.rows || work.queries || work.columns)) abort();
    bw_free(&work);
    fclose(file);
}

int main(void)
{
    if (BW_COLS != 6 || strcmp(bw_names[4], "log_id") ||
        strcmp(bw_names[5], "device_id") ||
        strcmp(bw_pipes[4], "h(sub(r,-8,8))") ||
        strcmp(bw_pipes[5], "h(sub(r,-8,8))")) abort();
    verify("FBW1", 4, 1, 1, 0, 1);
    verify("FBW2", 6, 5, 1, 0, 1);
    verify("FBW1", 4, 5, 1, 0, 0);
    verify("FBW2", 5, 4, 1, 0, 0);
    verify("FBW2", 6, 6, 1, 0, 0);
    verify("FBW2", 6, 5, 2, 0, 0);
    verify("FBW2", 6, 5, 1, 1, 0);
    verify("FBW3", 6, 1, 1, 0, 0);
    puts("PASS: legacy/six-column workloads, suffix pipelines, malformed inputs");
    return 0;
}
