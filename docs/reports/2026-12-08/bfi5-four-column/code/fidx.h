#ifndef FIDX_H
#define FIDX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FIDX_MAGIC "FIDX"
#define FIDX_VERSION 1u
#define FIDX_SOURCE_BYTES 32u
#define FIDX_MIN_ROWS 1024u
#define FIDX_MAX_ROWS 16777216u
#define FIDX_MAX_GROUPS 1048576u
#define FIDX_MAX_COLUMNS 1024u

/* Dynamic section types in the FIDX section directory (zero redundancy). */
typedef enum {
  FIDX_SEC_ROWS = 1,    /* G * u32 Parquet row counts */
  FIDX_SEC_COLUMNS = 2, /* C column descriptors + per-group layout table */
  FIDX_SEC_TAGS =
      3, /* Contiguous 32B blocks: 16 * u16 fp16 (0 = EMPTY sentinel) */
  FIDX_SEC_REFS =
      4, /* Parallel refs: 16*u16 (REF16) or 16*u32 (REF32 w/ omit count) */
  FIDX_SEC_POSTINGS =
      5, /* Compact entropy-coded postings (1B short / 17B BP128 skip) */
  FIDX_SEC_PAGE_MAP = 6 /* Optional embedded binary Parquet page directory */
} fidx_section_type;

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
typedef enum { FIDX_OPEN_FAST = 0, FIDX_OPEN_VERIFY = 1 } fidx_open_flags;

// cpp-lint: external-api
typedef struct fidx_col_writer fidx_col_writer;
// cpp-lint: external-api
typedef struct fidx_built_group fidx_built_group;
// cpp-lint: external-api
typedef struct fidx_file fidx_file;
// cpp-lint: external-api
typedef struct fidx_reader fidx_reader;
// cpp-lint: external-api
typedef struct fidx_scratch fidx_scratch;

/* Free-function callbacks (reader API never exports internal dynamic arrays).
 */
typedef bool (*fidx_row_emit_fn)(void *ctx, uint32_t row);
typedef void (*fidx_free_fn)(void *ptr);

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
  fidx_status status;
  uint32_t count; /* Exact row count even when status == FIDX_UNAVAILABLE
                     (omitted >3%). */
} fidx_group_probe;

typedef struct {
  uint32_t occupied_slots;
  uint32_t omitted_slots;
  uint32_t omitted_rows;
  uint32_t largest_slot;
  uint32_t inline_slots;
} fidx_group_stats;

typedef struct {
  uint32_t type;
  uint32_t flags;
  uint64_t offset;
  uint64_t size;
} fidx_section_info;

/* ---- Writer API ---- */

fidx_status fidx_col_writer_open(fidx_col_writer **out, const char *column,
                                 const char *pipeline, uint64_t seed,
                                 uint32_t group_count,
                                 const uint32_t *group_rows);
fidx_status fidx_col_writer_skip(fidx_col_writer *writer);
fidx_status fidx_col_writer_begin(fidx_col_writer *writer);
fidx_status fidx_col_writer_add(fidx_col_writer *writer, const void *key,
                                size_t key_size);
fidx_status fidx_col_writer_batch(fidx_col_writer *writer,
                                  const fidx_binary_batch *batch);
fidx_status fidx_col_writer_end(fidx_col_writer *writer);

fidx_status fidx_build_group(const fidx_col_writer *writer, uint32_t group,
                             const fidx_binary_batch *batches,
                             size_t batch_count, fidx_built_group **out);
fidx_status fidx_col_writer_append_group(fidx_col_writer *writer,
                                         const fidx_built_group *group);
// cpp-lint: external-api
void fidx_built_group_free(fidx_built_group *group);

fidx_group_stats fidx_col_writer_group_stats(const fidx_col_writer *writer);
// cpp-lint: external-api
void fidx_col_writer_close(fidx_col_writer *writer);

fidx_status fidx_publish(const char *path,
                         const uint8_t source[FIDX_SOURCE_BYTES],
                         fidx_col_writer *const *columns, size_t column_count,
                         const void *page_map, size_t page_map_size);

/* ---- Reader API (zero dynamic-array exports; caller buffer or free-function
 * callbacks) ---- */

fidx_status fidx_verify_file(const char *path);
fidx_status fidx_open(fidx_file **out, const char *path,
                      const uint8_t source[FIDX_SOURCE_BYTES],
                      fidx_open_flags flags);
// cpp-lint: external-api
void fidx_close(fidx_file *file);

uint32_t fidx_group_count(const fidx_file *file);
uint32_t fidx_group_row_count(const fidx_file *file, uint32_t group);
uint32_t fidx_column_count(const fidx_file *file);
uint32_t fidx_section_count(const fidx_file *file);
fidx_status fidx_section_get(const fidx_file *file, uint32_t index,
                             fidx_section_info *out);
fidx_status fidx_page_map_copy(const fidx_file *file, void *out_buf,
                               size_t out_cap, size_t *out_size);

fidx_status fidx_column(const fidx_file *file, const char *column,
                        fidx_reader **out);
// cpp-lint: external-api
void fidx_reader_close(fidx_reader *reader);

fidx_status fidx_scratch_open(fidx_scratch **out);
fidx_status fidx_scratch_reserve(fidx_scratch *scratch, uint32_t max_rows,
                                 size_t max_terms);
// cpp-lint: external-api
void fidx_scratch_close(fidx_scratch *scratch);

/* Writes sorted candidate row IDs into caller's [out_rows, out_rows + out_cap).
 * For omitted slots (> 3% of group_rows), sets *out_count = exact row_count and
 * returns FIDX_UNAVAILABLE (no row IDs stored). */
fidx_status fidx_lookup_into(const fidx_reader *reader, uint32_t group,
                             uint32_t group_rows, fidx_predicate predicate,
                             const void *key, size_t key_size,
                             fidx_scratch *scratch, uint32_t *out_rows,
                             uint32_t out_cap, uint32_t *out_count);

/* Selection pushdown for AND-chains: intersects usable terms (smallest first),
 * then enforces the <= 1/1000 pushdown threshold. If final selection > 1/1000
 * of group_rows, sets *out_count = final_count and returns FIDX_UNAVAILABLE
 * (do not pushdown; scan group sequentially). */
fidx_status fidx_and_into(uint32_t group, uint32_t group_rows,
                          const fidx_term *terms, size_t term_count,
                          fidx_scratch *scratch, uint32_t *out_rows,
                          uint32_t out_cap, uint32_t *out_count);

/* Free-function streaming pushdown (zero buffer management by caller). */
fidx_status fidx_select_and(uint32_t group, uint32_t group_rows,
                            const fidx_term *terms, size_t term_count,
                            fidx_scratch *scratch, fidx_row_emit_fn emit,
                            void *ctx, uint32_t *out_count);

/* Entropy/Bernoulli page-hit pushdown decision:
 * returns true iff expected Parquet page hit fraction justifies selection
 * pushdown. When pages_in_group == 0, applies the exact 1/1000 threshold. */
bool fidx_should_pushdown(uint32_t selected, uint32_t group_rows,
                          uint32_t pages_in_group);

fidx_status fidx_key_prepare(const fidx_reader *reader,
                             fidx_predicate predicate, const void *key,
                             size_t key_size, fidx_prepared_key *out);
fidx_status fidx_probe_groups(const fidx_reader *reader,
                              const fidx_prepared_key *key,
                              uint32_t first_group, uint32_t count,
                              fidx_group_probe *out);

fidx_status fidx_parquet_identity(const char *parquet_path,
                                  uint8_t out[FIDX_SOURCE_BYTES]);
const char *fidx_status_string(fidx_status status);

#ifdef __cplusplus
}
#endif
#endif
