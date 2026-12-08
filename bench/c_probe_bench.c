#define _POSIX_C_SOURCE 200809L
#include "fidx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: c_probe_bench <parquet> <fidx> <col> <hit_key>\n");
        return 1;
    }
    uint8_t src[FIDX_SOURCE_BYTES];
    if (fidx_parquet_identity(argv[1], src) != FIDX_OK) return 2;
    fidx_file *f = NULL;
    if (fidx_open(&f, argv[2], src, FIDX_OPEN_FAST) != FIDX_OK) return 3;
    fidx_reader *r = NULL;
    if (fidx_column(f, argv[3], &r) != FIDX_OK) return 4;

    uint32_t g = fidx_group_count(f);
    fidx_group_probe *probes = malloc((size_t)g * sizeof(*probes));
    fidx_prepared_key pk_miss, pk_hit;
    fidx_key_prepare(r, FIDX_EQ, "999999999", 9, &pk_miss);
    fidx_key_prepare(r, FIDX_EQ, argv[4], strlen(argv[4]), &pk_hit);

    /* Warmup */
    for (int i = 0; i < 1000; ++i) {
        fidx_probe_groups(r, &pk_miss, 0, g, probes);
        fidx_probe_groups(r, &pk_hit, 0, g, probes);
    }

    const int N = 100000;
    uint64_t t0 = now_ns();
    uint64_t sink = 0;
    for (int i = 0; i < N; ++i) {
        fidx_probe_groups(r, &pk_miss, 0, g, probes);
        sink += probes[0].count;
    }
    double miss_us = (double)(now_ns() - t0) / (double)N / 1e3;

    t0 = now_ns();
    for (int i = 0; i < N; ++i) {
        fidx_probe_groups(r, &pk_hit, 0, g, probes);
        for (uint32_t j = 0; j < g; ++j) sink += probes[j].count;
    }
    double hit_us = (double)(now_ns() - t0) / (double)N / 1e3;

    printf("pure-C warm probe (%s.%s, %u groups): miss=%.3f us (%.1f ns/group) | hit=%.3f us (sink=%llu)\n",
           argv[2], argv[3], g, miss_us, (miss_us * 1e3) / (double)g, hit_us, (unsigned long long)sink);

    free(probes);
    fidx_reader_close(r);
    fidx_close(f);
    return 0;
}
