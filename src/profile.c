#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    fidx_key_view key;
    uint32_t slot, count;
} fx_sample;

static int compare_keys(const void *a, const void *b)
{
    fidx_key_view x = ((const fx_sample *)a)->key, y = ((const fx_sample *)b)->key;
    size_t prefix = x.size < y.size ? x.size : y.size;
    int difference = prefix ? memcmp(x.data, y.data, prefix) : 0;
    return difference ? difference : (x.size > y.size) - (x.size < y.size);
}

static int compare_slots(const void *a, const void *b)
{
    uint32_t x = ((const fx_sample *)a)->slot, y = ((const fx_sample *)b)->slot;
    return (x > y) - (x < y);
}

static double group_keys(fx_sample *samples, uint32_t n, fx_slot_map map,
                         fidx_hash hash, uint64_t seed, fidx_pipeline_stats *stats,
                         uint64_t *square_sum)
{
    qsort(samples, n, sizeof(*samples), compare_keys);
    double frequency_log_sum = 0, bytes = 0;
    uint32_t distinct = 0;
    uint64_t squares = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t j = i + 1;
        while (j < n && !compare_keys(&samples[i], &samples[j])) ++j;
        uint32_t count = j - i;
        frequency_log_sum += count * log2(count);
        if (stats) {
            fidx_key_view key = samples[i].key;
            bytes += (double)key.size * count;
            squares += (uint64_t)count * count;
            uint64_t h = fx_hash(key.data, key.size, (fx_pipeline){0}, hash, seed);
            samples[distinct++] = (fx_sample){.slot = fx_slot(h, map), .count = count};
        }
        i = j;
    }
    if (stats) {
        stats->distinct = distinct;
        stats->mean_bytes = bytes / n;
        stats->mean_equal_candidates = (double)squares / n;
        *square_sum = squares;
    }
    return log2(n) - frequency_log_sum / n;
}

static void group_slots(fx_sample *samples, uint32_t rows, fidx_pipeline_stats *stats)
{
    uint32_t n = stats->distinct;
    qsort(samples, n, sizeof(*samples), compare_slots);
    uint64_t squares = 0;
    for (uint32_t i = 0; i < n;) {
        uint32_t slot = samples[i].slot, count = 0;
        do {
            count += samples[i++].count;
        } while (i < n && samples[i].slot == slot);
        ++stats->occupied_slots;
        if (count > stats->largest_slot) stats->largest_slot = count;
        if (fx_omit(count, rows)) stats->omitted_rows += count;
        squares += (uint64_t)count * count;
    }
    stats->mean_slot_candidates = (double)squares / stats->nonnull;
}

static void slice_keys(fx_sample *samples, const fidx_key_view *keys, uint32_t count,
                       fx_pipeline pipeline)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (keys[i].data) samples[n++] = (fx_sample){.key = fx_slice(keys[i], pipeline)};
}

fidx_status fidx_profile_pipelines(const fidx_key_view *keys, uint32_t count,
                                    uint32_t rows, fidx_hash hash, uint64_t seed,
                                    const char *const *pipelines, size_t candidates,
                                    fidx_pipeline_stats *stats, size_t *best)
{
    if (!best || !stats || !pipelines || !candidates || (count && !keys) ||
        count > rows || rows > FIDX_MAX_ROWS || !fx_valid_hash(hash))
        return FIDX_INVALID;
    *best = SIZE_MAX;
    for (size_t i = 0; i < candidates; ++i) {
        fx_pipeline pipeline;
        const char *text = pipelines[i];
        if (!text || strnlen(text, FX_PIPE_MAX + 1) > FX_PIPE_MAX ||
            !fx_parse(text, &pipeline)) return FIDX_INVALID;
        stats[i] = (fidx_pipeline_stats){0};
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (!keys[i].data && keys[i].size) return FIDX_INVALID;
        n += keys[i].data != NULL;
    }
    if (!n) return FIDX_UNAVAILABLE;
    fx_sample *samples = malloc((size_t)n * sizeof(*samples));
    if (!samples) return FIDX_NOMEM;
    slice_keys(samples, keys, count, (fx_pipeline){0});
    double original = group_keys(samples, n, (fx_slot_map){0}, hash, seed, NULL, NULL);
    fx_slot_map map = fx_slot_map_for(rows);
    uint64_t best_squares = UINT64_MAX;
    double best_bytes = 0;
    for (size_t i = 0; i < candidates; ++i) {
        fx_pipeline p;
        (void)fx_parse(pipelines[i], &p);
        slice_keys(samples, keys, count, p);
        fidx_pipeline_stats *s = &stats[i];
        s->nonnull = n;
        uint64_t squares;
        s->entropy_bits = group_keys(samples, n, map, hash, seed, s, &squares);
        s->conditional_bits = original > s->entropy_bits ? original - s->entropy_bits : 0;
        group_slots(samples, rows, s);
        if (squares < best_squares || (squares == best_squares && s->mean_bytes < best_bytes)) {
            best_squares = squares;
            best_bytes = s->mean_bytes;
            *best = i;
        }
    }
    free(samples);
    return FIDX_OK;
}
