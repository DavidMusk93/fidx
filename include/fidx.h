#ifndef FIDX_H
#define FIDX_H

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

/* Dynamic section types in the FIDX section directory. */
typedef enum {
    FIDX_SEC_ROWS     = 1, /* G * u32 Parquet row counts */
    FIDX_SEC_COLUMNS  = 2, /* C column descriptors + per-group layout table */
    FIDX_SEC_FILTERS  = 3, /* Contiguous 32-byte Split-Block Bloom records */
    FIDX_SEC_BUCKETS  = 4, /* Contiguous 96-byte 16-slot (fp16[16], ref32[16]) buckets */
    FIDX_SEC_POSTINGS = 5, /* Contiguous StreamVByte / 4-lane BP128 posting frames */
    FIDX_SEC_PAGE_MAP = 6  /* Optional binary Parquet page directory */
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
typedef struct fidx_scratch fidx_scratch;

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
    uint32_t *rows;
    uint32_t count;
} fidx_rows;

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
    uint32_t count;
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

/* ---- Writer API (builds in-memory column builders, publishes one isolated .fidx) ---- */

fidx_status fidx_col_writer_open(fidx_col_writer **out, const char *column,
                                 const char *pipeline, uint64_t seed,
                                 uint32_t group_count, const uint32_t *group_rows);
fidx_status fidx_col_writer_skip(fidx_col_writer *writer);
fidx_status fidx_col_writer_begin(fidx_col_writer *writer);
fidx_status fidx_col_writer_add(fidx_col_writer *writer, const void *key, size_t key_size);
fidx_status fidx_col_writer_batch(fidx_col_writer *writer, const fidx_binary_batch *batch);
fidx_status fidx_col_writer_end(fidx_col_writer *writer);

/* Stateless parallel group builder: safe to call concurrently across groups. */
fidx_status fidx_build_group(const fidx_col_writer *writer, uint32_t group,
                             const fidx_binary_batch *batches, size_t batch_count,
                             fidx_built_group **out);
fidx_status fidx_col_writer_append_group(fidx_col_writer *writer, const fidx_built_group *group);
void fidx_built_group_free(fidx_built_group *group);

fidx_group_stats fidx_col_writer_group_stats(const fidx_col_writer *writer);
void fidx_col_writer_close(fidx_col_writer *writer);

/* Atomically publish 1..N column writers + optional embedded PAGE_MAP into one
 * standalone .fidx file (single fsync + rename + parent dir fsync). */
fidx_status fidx_publish(const char *path, const uint8_t source[FIDX_SOURCE_BYTES],
                         fidx_col_writer *const *columns, size_t column_count,
                         const void *page_map, size_t page_map_size);

/* ---- Reader API (zero-copy mmap, zero hot-path CRC, zero-alloc scratch) ---- */

fidx_status fidx_verify_file(const char *path);
fidx_status fidx_open(fidx_file **out, const char *path,
                      const uint8_t source[FIDX_SOURCE_BYTES], fidx_open_flags flags);
void fidx_close(fidx_file *file);

uint32_t fidx_group_count(const fidx_file *file);
const uint32_t *fidx_group_rows(const fidx_file *file);
uint32_t fidx_column_count(const fidx_file *file);
uint32_t fidx_section_count(const fidx_file *file);
fidx_status fidx_section_get(const fidx_file *file, uint32_t index, fidx_section_info *out);
fidx_status fidx_page_map(const fidx_file *file, const uint8_t **data, size_t *size);

/* Borrow a lightweight column reader (valid while fidx_file is open). */
fidx_status fidx_column(const fidx_file *file, const char *column, fidx_reader **out);
void fidx_reader_close(fidx_reader *reader);

/* Reusable zero-alloc scratch workspace for hot lookups and conjunctions. */
fidx_status fidx_scratch_open(fidx_scratch **out);
fidx_status fidx_scratch_reserve(fidx_scratch *scratch, uint32_t max_rows, size_t max_terms);
void fidx_scratch_close(fidx_scratch *scratch);

fidx_status fidx_lookup_into(const fidx_reader *reader, uint32_t group, uint32_t group_rows,
                             fidx_predicate predicate, const void *key, size_t key_size,
                             fidx_scratch *scratch, fidx_rows *out);
fidx_status fidx_and_into(uint32_t group, uint32_t group_rows, const fidx_term *terms,
                          size_t term_count, fidx_scratch *scratch, fidx_rows *out);

fidx_status fidx_key_prepare(const fidx_reader *reader, fidx_predicate predicate,
                             const void *key, size_t key_size, fidx_prepared_key *out);
fidx_status fidx_probe_groups(const fidx_reader *reader, const fidx_prepared_key *key,
                              uint32_t first_group, uint32_t count, fidx_group_probe *out);

/* Fast Parquet EOF footer identity: SHA-256(u64_le(file_size) || footer || u32_le(footer_len)). */
fidx_status fidx_parquet_identity(const char *parquet_path, uint8_t out[FIDX_SOURCE_BYTES]);

const char *fidx_status_string(fidx_status status);

#ifdef __cplusplus
}
#endif
#endif
