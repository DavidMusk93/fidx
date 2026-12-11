#ifndef FIDX_H
#define FIDX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FIDX_MAGIC         "FIDX"
#define FIDX_VERSION       1u
#define FIDX_SOURCE_BYTES  32u
#define FIDX_MIN_ROWS      1024u
#define FIDX_MAX_ROWS      16777216u
#define FIDX_MAX_GROUPS    1048576u
#define FIDX_MAX_COLUMNS   1024u
#define FIDX_BLOCKS        63u /* 63 exact sub-row-group blocks per RG (bits 0..62) */
#define FIDX_ALL_BLOCKS    ((UINT64_C(1) << FIDX_BLOCKS) - UINT64_C(1))

/* Dynamic section types in the FIDX section directory. */
typedef enum {
    FIDX_SEC_ROWS     = 1, /* G * u32 Parquet row counts */
    FIDX_SEC_COLUMNS  = 2, /* C sorted column descriptors + G * 16B dual-ribbon layouts */
    FIDX_SEC_RIBBON1  = 3, /* Primary 128-bit Ribbon (progressive per-stripe FP/BLK bit-planes) */
    FIDX_SEC_RIBBON2  = 4, /* Secondary 128-bit Ribbon (4..64-bit bit-sliced): (fp1 << B) | exact mask */
    FIDX_SEC_BUCKETS  = 5, /* Optional Delta+Varint exact Parquet page-aligned bucket end-rows */
    FIDX_SEC_PAGE_MAP = 6, /* Optional embedded binary Parquet page directory */
    FIDX_SEC_BUMP     = 7, /* Optional BuRR bumped-key overflow table (sorted u64 hash + u16 val) */
    FIDX_SEC_GLOBAL   = 8  /* Optional cardinality-gated file-level Global Ribbon (blk_bits==0) */
} fidx_section_type;

typedef enum {
    FIDX_OK          = 0,
    FIDX_UNAVAILABLE = 1,
    FIDX_INVALID     = -1,
    FIDX_IO          = -2,
    FIDX_NOMEM       = -3,
    FIDX_CORRUPT     = -4,
    FIDX_MISMATCH    = -5
} fidx_status;

typedef enum { FIDX_EQ = 1, FIDX_PREFIX = 2 } fidx_predicate;
typedef enum { FIDX_OPEN_FAST = 0, FIDX_OPEN_VERIFY = 1 } fidx_open_flags;

typedef struct fidx_col_writer fidx_col_writer;
typedef struct fidx_built_group fidx_built_group;
typedef struct fidx_file fidx_file;
typedef struct fidx_reader fidx_reader;

/* Free-function callback for streaming coalesced [start_row, end_row) selection pushdown. */
typedef bool (*fidx_range_emit_fn)(void *ctx, uint32_t start_row, uint32_t end_row);

typedef struct {
    uint32_t count;
    const void *offsets;
    size_t offsets_size;
    unsigned offset_width; /* 4 or 8 */
    const void *data;
    size_t data_size;
    const uint8_t *validity;
    size_t validity_size;
    uint32_t start;
} fidx_binary_batch;

typedef struct {
    fidx_reader *index; /* NULL denotes an unindexed/skipped term. */
    fidx_predicate predicate;
    const void *key;
    size_t key_size;
} fidx_term;

typedef struct {
    const fidx_reader *reader;
    uint64_t hash;
    size_t size;
    fidx_predicate predicate;
} fidx_prepared_key;

typedef struct {
    uint32_t distinct_keys;
    uint32_t single_block_keys;
    uint32_t multi_block_keys;
    uint32_t hot_omitted_keys;
    uint32_t fuse_slots;
} fidx_group_stats;

typedef struct {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t size;
} fidx_section_info;

typedef struct {
    uint64_t distinct_est;  /* Estimated total distinct keys across file (from r1.nblocks) */
    uint32_t avg_blk_bits;  /* Average blk_bits across non-empty groups (0 = GLOBAL / RG-only) */
    uint8_t  is_global;     /* 1 if promoted to file-level GLOBAL Ribbon (624 B 1-probe) */
    uint8_t  striped;       /* 1 if Tier 2 256-stripe layout */
} fidx_col_stats;

typedef struct {
    const char *column;
    fidx_predicate predicate;
    const void *key;
    size_t key_size;
} fidx_col_pred;

typedef struct fidx_eval_plan fidx_eval_plan;

/* ---- Writer API ---- */

fidx_status fidx_col_writer_open(fidx_col_writer **out, const char *column,
                                 const char *pipeline, uint64_t seed,
                                 uint32_t group_count, const uint32_t *group_rows);
fidx_status fidx_col_writer_skip(fidx_col_writer *writer);
fidx_status fidx_col_writer_begin(fidx_col_writer *writer);
fidx_status fidx_col_writer_add(fidx_col_writer *writer, const void *key, size_t key_size);
fidx_status fidx_col_writer_batch(fidx_col_writer *writer, const fidx_binary_batch *batch);
/* Optional exact Parquet page end-rows before fidx_col_writer_end():
 * Chooses minimal blk_bits = ceil(log2(page_count + 2)) and aligns buckets 1:1 to pages. */
fidx_status fidx_col_writer_set_pages(fidx_col_writer *writer, const uint32_t *page_ends,
                                      uint32_t page_count);
fidx_status fidx_col_writer_end(fidx_col_writer *writer);

fidx_status fidx_build_group(const fidx_col_writer *writer, uint32_t group,
                             const fidx_binary_batch *batches, size_t batch_count,
                             fidx_built_group **out);
fidx_status fidx_col_writer_append_group(fidx_col_writer *writer, const fidx_built_group *group);
void fidx_built_group_free(fidx_built_group *group);

fidx_group_stats fidx_col_writer_group_stats(const fidx_col_writer *writer);
void fidx_col_writer_close(fidx_col_writer *writer);

fidx_status fidx_publish(const char *path, const uint8_t source[FIDX_SOURCE_BYTES],
                         fidx_col_writer *const *columns, size_t column_count,
                         const void *page_map, size_t page_map_size);

/* ---- Reader API (zero dynamic-array exports, 1-OS-page branchless 128-bit Ribbon 63-block pushdown) ---- */

fidx_status fidx_verify_file(const char *path);
/* Open a sidecar file.
 * Pass source != NULL to verify the 32-byte Parquet identity, or source == NULL when the
 * external catalog / metadata cache already guarantees sidecar-to-Parquet binding (0 overhead). */
fidx_status fidx_open(fidx_file **out, const char *path,
                      const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags);
/* Zero-Thrift fast open: computes SHA-NI parquet identity from raw EOF tail (no Thrift parse)
 * and opens sidecar in one call, enabling 0-hit bypass of external Parquet metadata parsing. */
fidx_status fidx_open_parquet(fidx_file **out, const char *sidecar_path,
                              const char *parquet_path, fidx_open_flags flags);
void fidx_close(fidx_file *file);

uint32_t fidx_group_count(const fidx_file *file);
uint32_t fidx_group_row_count(const fidx_file *file, uint32_t group);
uint32_t fidx_column_count(const fidx_file *file);
uint32_t fidx_section_count(const fidx_file *file);
fidx_status fidx_section_get(const fidx_file *file, uint32_t index, fidx_section_info *out);
fidx_status fidx_column_stats(const fidx_file *file, const char *column, fidx_col_stats *out);
fidx_status fidx_page_map_copy(const fidx_file *file, void *out_buf, size_t out_cap, size_t *out_size);

fidx_status fidx_column(const fidx_file *file, const char *column, fidx_reader **out);
void fidx_reader_close(fidx_reader *reader);

/* Lookup 63-bit block selection mask (1-OS-page branchless 128-bit Ribbon).
 * *out_mask == 0 means definite miss (skip entire row group).
 * Returns FIDX_UNAVAILABLE if group is skipped/hot or predicate unsupported. */
fidx_status fidx_lookup_blocks(const fidx_reader *reader, uint32_t group, uint32_t group_rows,
                               fidx_predicate predicate, const void *key, size_t key_size,
                               uint64_t *out_mask);

/* Multi-column AND conjunction: single bitwise & across terms.
 * Returns FIDX_UNAVAILABLE if final selection exceeds pushdown cutoff (>50% blocks). */
fidx_status fidx_and_blocks(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                            size_t term_count, uint64_t *out_mask);

/* Prepared cross-group probe: hash once, probe all groups into caller's mask array. */
fidx_status fidx_key_prepare(const fidx_reader *reader, fidx_predicate predicate,
                             const void *key, size_t key_size, fidx_prepared_key *out);
fidx_status fidx_probe_groups(const fidx_reader *reader, const fidx_prepared_key *key,
                              uint32_t first_group, uint32_t count, uint64_t *out_masks);

/* Convert selection mask into coalesced [start_row, end_row) ranges.
 * Pass reader (non-NULL) for fidx_lookup_blocks / fidx_probe_groups (exact-page aware),
 * or reader == NULL for fidx_and_blocks (uniform 63-bit canonical mask). */
void fidx_block_row_range(uint32_t group_rows, uint32_t block,
                          uint32_t *start_row, uint32_t *end_row);
uint32_t fidx_emit_ranges(const fidx_reader *reader, uint32_t group, uint32_t group_rows,
                          uint64_t block_mask, fidx_range_emit_fn emit, void *ctx);

/* ---- High-Level Pushdown Plan API (Directions 2 & 3: Cardinality-Ordered AND/IN + Exact 2-Pointer Merge) ---- */

/* Multi-column AND pushdown plan: auto-orders [GLOBAL -> high-cardinality -> low-cardinality],
 * short-circuits across all row groups (zero I/O on pruned RGs/columns), Buddy-backed zero malloc. */
fidx_status fidx_eval_and(const fidx_file *file,
                          const fidx_col_pred *preds, size_t pred_count,
                          fidx_eval_plan **out_plan,
                          uint32_t *out_surviving_groups);

/* Single-column multi-key OR / IN (k1, ..., km) pushdown plan with stripe locality & full-RG short-circuit. */
fidx_status fidx_eval_in(const fidx_file *file, const char *column, fidx_predicate predicate,
                         const void *const *keys, const size_t *key_sizes, size_t key_count,
                         fidx_eval_plan **out_plan,
                         uint32_t *out_surviving_groups);

/* Check if row group survived (1/0) and emit exact coalesced, strictly increasing [start_row, end_row)
 * ranges via O(k1 + k2) monotonic two-pointer intersection (zero canonical63 rounding loss!). */
int fidx_eval_group_alive(const fidx_eval_plan *plan, uint32_t group);
uint32_t fidx_eval_emit_ranges(const fidx_eval_plan *plan, uint32_t group,
                               fidx_range_emit_fn emit, void *ctx);
void fidx_eval_plan_close(fidx_eval_plan *plan);

fidx_status fidx_parquet_identity(const char *parquet_path, uint8_t out[FIDX_SOURCE_BYTES]);
const char *fidx_status_string(fidx_status status);

#ifdef __cplusplus
}
#endif
#endif
