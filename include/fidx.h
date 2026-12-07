#ifndef FIDX_H
#define FIDX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FIDX_SOURCE_BYTES 32
#define FIDX_MIN_ROWS 1024u
#define FIDX_MAX_ROWS 16777216u
#define FIDX_MAX_GROUPS 1048576u
#define FIDX_DEFAULT_CACHE_BYTES (8u * 1024 * 1024)

typedef enum {
    FIDX_OK = 0,
    FIDX_UNAVAILABLE = 1,
    FIDX_INVALID = -1,
    FIDX_IO = -2,
    FIDX_NOMEM = -3,
    FIDX_CORRUPT = -4,
    FIDX_MISMATCH = -5
} fidx_status;

typedef enum { FIDX_EQ = 1, FIDX_PREFIX = 2 } fidx_predicate;
typedef enum { FIDX_HASH_FNV_MIX = 1, FIDX_HASH_XXH64 = 2 } fidx_hash;
typedef enum { FIDX_BITMAP_AUTO = 0, FIDX_BITMAP_RAW = 1 } fidx_bitmap_mode;
typedef struct fidx_writer fidx_writer;
typedef struct fidx_reader fidx_reader;

typedef struct {
    uint32_t *rows;
    uint32_t count;
} fidx_rows;

typedef struct {
    fidx_reader *index; /* NULL denotes a missing or rejected index. */
    fidx_predicate predicate;
    const void *key;
    size_t key_size;
} fidx_term;

typedef struct {
    uint32_t occupied_slots, omitted_slots, omitted_rows, largest_slot;
} fidx_group_stats;

typedef struct {
    uint64_t bytes_read, group_reads;
} fidx_reader_stats;

typedef struct {
    const void *data;
    size_t size;
} fidx_key_view;

typedef struct {
    double entropy_bits;           /* Shannon entropy of transformed bytes. */
    double conditional_bits;       /* H(original bytes | transformed bytes). */
    double mean_bytes;             /* Bytes passed to the hash per non-null row. */
    double mean_equal_candidates;  /* Mean transform bucket size for a sampled row. */
    double mean_slot_candidates;   /* Mean actual hash slot size for a sampled row. */
    uint32_t nonnull, distinct, occupied_slots, largest_slot, omitted_rows;
} fidx_pipeline_stats;

/* Profile candidate DSLs on caller-supplied byte views from one group.
 * NULL data with zero size is null; a non-NULL empty key is a value.
 * count <= group_rows <= FIDX_MAX_ROWS. Use all rows for exact group slot
 * counts and omission; for a sample, counts are observed, not extrapolated.
 * stats has one entry per candidate. best minimizes mean_equal_candidates,
 * then mean_bytes, then input ordinal. Filter candidates for supported
 * predicates before calling; use fidx_writer_open[_hash] with the winner.
 * Returns UNAVAILABLE for an all-null or empty sample, with best=SIZE_MAX.
 * This build-time analysis uses O(count) scratch and does not modify input. */
fidx_status fidx_profile_pipelines(const fidx_key_view *keys, uint32_t count,
                                    uint32_t group_rows, fidx_hash hash, uint64_t seed,
                                    const char *const *pipelines, size_t pipeline_count,
                                    fidx_pipeline_stats *stats, size_t *best);

/* source identifies one immutable Parquet snapshot, including its row order.
 * The writer copies its inputs. Groups are submitted in metadata order. */
fidx_status fidx_writer_open(fidx_writer **out, const char *path,
                            const uint8_t source[FIDX_SOURCE_BYTES],
                            const char *column, const char *pipeline, uint64_t seed,
                            uint32_t group_count, const uint32_t *group_rows);
/* The legacy entry point writes FIDX_HASH_FNV_MIX. Readers obtain the hash
 * identifier from the checked header. */
fidx_status fidx_writer_open_hash(fidx_writer **out, const char *path,
                                 const uint8_t source[FIDX_SOURCE_BYTES],
                                 const char *column, const char *pipeline, fidx_hash hash,
                                 uint64_t seed, uint32_t group_count, const uint32_t *group_rows);
/* Before submitting any group, select AUTO (default, v2) or RAW (v1 for
 * older readers). AUTO picks the smaller occupancy payload in each group. */
fidx_status fidx_writer_set_bitmap_mode(fidx_writer *writer, fidx_bitmap_mode mode);
/* Opt in to the v3 layout before submitting any group. */
fidx_status fidx_writer_use_v3(fidx_writer *writer);
fidx_status fidx_writer_skip(fidx_writer *writer);
fidx_status fidx_writer_begin(fidx_writer *writer);
/* A NULL key with size zero is null. Pass a non-NULL pointer for empty bytes. */
fidx_status fidx_writer_add(fidx_writer *writer, const void *key, size_t key_size);
/* Native-endian signed Arrow offsets, width 4 or 8. All buffer extents
 * are byte counts. NULL validity means all valid and requires size zero.
 * Data may be NULL only when its size is zero. */
fidx_status fidx_writer_batch(fidx_writer *writer, uint32_t count, const void *offsets,
                              size_t offsets_size, unsigned width,
                              const void *data, size_t data_size,
                              const uint8_t *validity, size_t validity_size, uint32_t start);
fidx_status fidx_writer_end(fidx_writer *writer);
/* Statistics for the most recently completed or skipped group. */
fidx_group_stats fidx_writer_group_stats(const fidx_writer *writer);
/* Publish by atomic replacement. Call close even after commit or any error. */
fidx_status fidx_writer_commit(fidx_writer *writer);
void fidx_writer_close(fidx_writer *writer);

/* Opens a single-column sidecar or a block package. The handle is bound
 * to the expected source and column. Keep the
 * opened file immutable; reopen to see an atomic replacement. Handles
 * cache validated groups and require external synchronization if shared. */
fidx_status fidx_reader_open(fidx_reader **out, const char *path,
                            const uint8_t source[FIDX_SOURCE_BYTES], const char *column);
void fidx_reader_close(fidx_reader *reader);
/* Per-handle budget shared by validated groups and retained miss bitmaps.
 * At most one eighth of it is spent on bitmaps. A group larger than the
 * budget can still be the sole cached group. Zero retains just one group. */
void fidx_reader_set_cache_bytes(fidx_reader *reader, size_t bytes);
/* Logical bytes requested from the sidecar, including validation reads. */
fidx_reader_stats fidx_reader_io_stats(const fidx_reader *reader);
/* For OK, rows are sorted and empty means definitely no matching rows.
 * For UNAVAILABLE, count can report the omitted slot's cardinality. Treat
 * every non-OK result as no narrowing. Release every result with rows_free. */
fidx_status fidx_lookup(fidx_reader *reader, uint32_t group, uint32_t group_rows,
                        fidx_predicate predicate, const void *key, size_t key_size,
                        fidx_rows *out);
/* Intersects usable lists first, then enforces the 0.1% limit. Always apply
 * the original terms to the final candidates (or normal Parquet read). */
fidx_status fidx_and(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                     size_t term_count, fidx_rows *out);
void fidx_rows_free(fidx_rows *rows);
const char *fidx_status_string(fidx_status status);

#ifdef __cplusplus
}
#endif
#endif
