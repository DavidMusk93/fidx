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
typedef enum { FIDX_HASH_FNV_MIX = 1, FIDX_HASH_XXH64 = 2, FIDX_HASH_XXH3_64 = 3 } fidx_hash;
typedef enum { FIDX_BITMAP_AUTO = 0, FIDX_BITMAP_RAW = 1 } fidx_bitmap_mode;
typedef enum { FIDX_OPEN_FAST = 0, FIDX_OPEN_VERIFY = 1 } fidx_open_flags;
typedef struct fidx_writer fidx_writer;
typedef struct fidx_reader fidx_reader;
typedef struct fidx_block fidx_block;
typedef struct fidx_scratch fidx_scratch;
typedef struct fidx_built_group fidx_built_group;

typedef struct {
    uint32_t count;
    const void *offsets;
    size_t offsets_size;
    unsigned offset_width;
    const void *data;
    size_t data_size;
    const uint8_t *validity;
    size_t validity_size;
    uint32_t start;
} fidx_binary_batch;

/* A view is optional; return NULL when a range cannot be mapped. A returned
 * view stays valid until release. read_ranges fills every destination in
 * order (or returns an error) and may combine overlapping or nearby ranges.
 * The provider owns synchronizing its callbacks across concurrent readers. */
typedef struct {
    uint64_t offset;
    size_t size;
    void *destination;
} fidx_io_range;

typedef struct {
    const uint8_t *(*mmap_view)(void *context, uint64_t offset, size_t size);
    fidx_status (*read_ranges)(void *context, const fidx_io_range *ranges, size_t count);
    void (*release)(void *context);
} fidx_io;

/* Initialize only with fidx_key_prepare, and use while reader is live. */
typedef struct {
    const fidx_reader *reader;
    uint64_t hash;
    size_t size;
    fidx_predicate predicate;
} fidx_prepared_key;

typedef struct { fidx_status status; uint32_t count; } fidx_group_probe;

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
 * identifier from the checked header. Selecting XXH3-64 selects v3. */
fidx_status fidx_writer_open_hash(fidx_writer **out, const char *path,
                                 const uint8_t source[FIDX_SOURCE_BYTES],
                                 const char *column, const char *pipeline, fidx_hash hash,
                                 uint64_t seed, uint32_t group_count, const uint32_t *group_rows);
/* Before submitting any group, select AUTO (default, v2) or RAW (v1 for
 * older readers). AUTO picks the smaller occupancy payload in each group. */
fidx_status fidx_writer_set_bitmap_mode(fidx_writer *writer, fidx_bitmap_mode mode);
/* Opt in to the v3 layout before submitting any group. */
fidx_status fidx_writer_use_v3(fidx_writer *writer);
/* Select the compact page-CRC layout before writing the first group. */
fidx_status fidx_writer_use_v4(fidx_writer *writer);
/* Select the compact layout with a single checksum for the published file. */
fidx_status fidx_writer_use_v5(fidx_writer *writer);
/* Select v6; block publication shares source identity and row counts once. */
fidx_status fidx_writer_use_v6(fidx_writer *writer);
/* For v6 before the first group: bit 0 dense Bloom, bit 1 dense buckets. */
fidx_status fidx_writer_set_layout_flags(fidx_writer *writer, uint16_t flags);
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
/* Build one v3/v4 group from Arrow binary batches with no writes or shared
 * scratch. Configure the writer once before starting workers. Build calls
 * may overlap one another and the ordered append calls, but the writer must
 * stay open and must not be reconfigured or committed until workers finish.
 * The batches are borrowed only for the duration of the call. Short groups
 * use fidx_writer_skip instead. On failure, *out is NULL. */
fidx_status fidx_build_group(const fidx_writer *writer, uint32_t group,
                             const fidx_binary_batch *batches, size_t count,
                             fidx_built_group **out);
/* Append the next group built for this writer. The caller owns the result
 * throughout and may free it immediately after append, including on error. */
fidx_status fidx_writer_append_group(fidx_writer *writer, const fidx_built_group *group);
void fidx_built_group_free(fidx_built_group *group);
/* Publish a FIDB from complete, uncommitted v3–v6 column writers with
 * matching source and row counts. Sync the package once before rename, then
 * sync its parent directory. V6 shares source/rows and stores headerless
 * column payloads; legacy members retain alignment and complete headers.
 * Writers still need to be closed by the caller. */
fidx_status fidx_block_commit(const char *path, fidx_writer *const *writers, size_t count);
/* Embed application-defined PAGE_MAP bytes under the same checksum as the v5
 * members. The map is borrowed for the duration of the call. */
fidx_status fidx_block_commit_with_page_map(const char *path, fidx_writer *const *writers,
                                            size_t count, const void *map, size_t map_size);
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
/* FAST trusts the immutable v5/v6 payload and checks structure as it is read.
 * VERIFY checks the entire published file once before opening. Legacy files
 * keep their original checks and return UNAVAILABLE for whole-file verify. */
fidx_status fidx_reader_open_ex(fidx_reader **out, const char *path,
                               const uint8_t source[FIDX_SOURCE_BYTES],
                               const char *column, fidx_open_flags flags);
fidx_status fidx_verify_file(const char *path);
void fidx_reader_close(fidx_reader *reader);
/* A block checks its envelope once. Column readers retain the immutable
 * snapshot independently and may outlive the block handle. */
fidx_status fidx_block_open(fidx_block **out, const char *path,
                           const uint8_t source[FIDX_SOURCE_BYTES]);
fidx_status fidx_block_open_ex(fidx_block **out, const char *path,
                              const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags);
/* Copies callbacks; takes ownership of context when out, io and source are
 * valid, including on open failure. release may be NULL. */
fidx_status fidx_block_open_io(fidx_block **out, uint64_t file_size,
                              const fidx_io *io, void *context,
                              const uint8_t source[FIDX_SOURCE_BYTES]);
fidx_status fidx_block_open_io_ex(fidx_block **out, uint64_t file_size,
                                 const fidx_io *io, void *context,
                                 const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags);
fidx_status fidx_block_column(const fidx_block *block, const char *column, fidx_reader **out);
/* Borrow a zero-copy map view until block close. Returns UNAVAILABLE if the
 * package has no map or the storage does not provide a mapped view. */
fidx_status fidx_block_page_map(const fidx_block *block, const uint8_t **map, size_t *map_size);
void fidx_block_close(fidx_block *block);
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
/* Reserve outside the query loop. Results borrow scratch memory until the
 * next use, reserve, or close. Do not pass them to fidx_rows_free. Insufficient
 * capacity returns FIDX_NOMEM. V3/v4 queries do not allocate; legacy readers can
 * still populate their validated group cache on demand. */
fidx_status fidx_scratch_open(fidx_scratch **out);
fidx_status fidx_scratch_reserve(fidx_scratch *scratch, uint32_t rows, size_t terms);
void fidx_scratch_close(fidx_scratch *scratch);
fidx_status fidx_lookup_into(fidx_reader *reader, uint32_t group, uint32_t group_rows,
                             fidx_predicate predicate, const void *key, size_t key_size,
                             fidx_scratch *scratch, fidx_rows *out);
fidx_status fidx_and_into(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                          size_t term_count, fidx_scratch *scratch, fidx_rows *out);
/* Hash once, then probe consecutive groups without decoding postings. Each
 * result has its own status; a non-OK result cannot narrow the scan. */
fidx_status fidx_key_prepare(const fidx_reader *reader, fidx_predicate predicate,
                             const void *key, size_t key_size, fidx_prepared_key *out);
fidx_status fidx_probe_groups(fidx_reader *reader, const fidx_prepared_key *key, uint32_t first,
                              uint32_t count, const uint32_t *group_rows, fidx_group_probe *out);
void fidx_rows_free(fidx_rows *rows);
const char *fidx_status_string(fidx_status status);

#ifdef __cplusplus
}
#endif
#endif
