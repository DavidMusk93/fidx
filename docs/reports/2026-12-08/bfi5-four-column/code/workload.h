#ifndef FIDX_BENCH_WORKLOAD_H
#define FIDX_BENCH_WORKLOAD_H

#include "fidx.h"
#include <stdio.h>

enum { BW_COLS = 4, BW_MAX_QUERIES = 4096, BW_MAX_KEY = 1 << 20 };

typedef struct {
  uint32_t column, predicate, size;
  char *key;
} bw_term;

typedef struct {
  uint32_t count, hits;
  bw_term terms[BW_COLS];
} bw_query;

typedef struct {
  uint8_t source[FIDX_SOURCE_BYTES];
  uint32_t groups, query_count, columns;
  uint32_t *rows;
  bw_query *queries;
} bw_workload;

#ifdef __cplusplus
extern "C" {
#endif
extern const char *const bw_names[BW_COLS];
extern const char *const bw_pipes[BW_COLS];
int readWorkloadBytes(FILE *file, void *data, size_t size);
int bw_u32(FILE *file, uint32_t *value);
int bw_load(const char *path, bw_workload *work);
void bw_free(bw_workload *work);
char *workloadPath(const char *dir, const char *name, const char *suffix);
int evictFile(const char *path);
#ifdef __cplusplus
}
#endif
#endif
