#include "workload.h"

#include <arrow/io/file.h>
#include <arrow/io/memory.h>
#include <arrow/util/config.h>
#include <openssl/evp.h>
#include <parquet/column_page.h>
#include <parquet/column_reader.h>
#include <parquet/encoding.h>
#include <parquet/file_reader.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Bytes = std::array<uint8_t, 32>;
using Rows = std::vector<uint32_t>;
using Hit = std::pair<uint32_t, uint32_t>;
using Hits = std::vector<std::vector<Hit>>;
using File = arrow::io::ReadableFile;
using Buffer = std::shared_ptr<arrow::Buffer>;
using Binary = parquet::ByteArrayType;
using Column = parquet::ByteArrayReader;
using Encoding = parquet::Encoding;

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

void check(fidx_status status) {
  require(status == FIDX_OK, fidx_status_string(status));
}

template <class T> T unwrap(arrow::Result<T> value) {
  if (!value.ok())
    throw std::runtime_error(value.status().ToString());
  return std::move(value).ValueOrDie();
}

double seconds(Clock::time_point start) {
  return std::chrono::duration<double>(Clock::now() - start).count();
}

std::optional<uint64_t> storageBytes() {
  std::ifstream input("/proc/self/io");
  uint64_t bytes;
  for (std::string label; input >> label >> bytes;)
    if (label == "read_bytes:")
      return bytes;
  return std::nullopt;
}

std::string readDelta(std::optional<uint64_t> before,
                      std::optional<uint64_t> after) {
  return before && after && *after >= *before ? std::to_string(*after - *before)
                                              : "null";
}

class Digest {
public:
  Digest() {
    require(ctx_ && EVP_DigestInit_ex(ctx_.get(), EVP_sha256(), nullptr) == 1,
            "SHA-256 initialization failed");
  }
  void add(const void *bytes, size_t size) {
    require(EVP_DigestUpdate(ctx_.get(), bytes, size) == 1,
            "SHA-256 update failed");
  }
  Bytes finish() {
    Bytes out;
    unsigned size = 0;
    require(EVP_DigestFinal_ex(ctx_.get(), out.data(), &size) == 1 &&
                size == out.size(),
            "SHA-256 finalization failed");
    return out;
  }

private:
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx_{EVP_MD_CTX_new(),
                                                               EVP_MD_CTX_free};
};

std::string hex(const Bytes &bytes) {
  std::string out;
  for (auto byte : bytes) {
    out += "0123456789abcdef"[byte >> 4];
    out += "0123456789abcdef"[byte & 15];
  }
  return out;
}

void sourceCheck(File &file, int64_t size, const bw_workload &work) {
  Digest hash;
  for (int64_t at = 0; at < size;) {
    int64_t count = std::min<int64_t>(size - at, 8 * 1024 * 1024);
    auto buf = unwrap(file.ReadAt(at, count));
    require(buf->size() == count, "truncated Parquet source");
    hash.add(buf->data(), static_cast<size_t>(count));
    at += count;
  }
  require(std::memcmp(work.source, hash.finish().data(), FIDX_SOURCE_BYTES) ==
              0,
          "Parquet SHA-256 differs from workload source");
}

std::string resultDigest(const Hits &hits) {
  Digest hash;
  for (uint32_t q = 0; q < hits.size(); ++q) {
    for (auto hit : hits[q]) {
      uint8_t wire[12];
      const uint32_t fields[] = {q, hit.first, hit.second};
      for (unsigned i = 0; i < 12; ++i)
        wire[i] = static_cast<uint8_t>(fields[i / 4] >> (8 * (i % 4)));
      hash.add(wire, sizeof(wire));
    }
  }
  return hex(hash.finish());
}

Hits readOracle(const std::string &path, const bw_workload &work) {
  std::unique_ptr<FILE, decltype(&fclose)> file(std::fopen(path.c_str(), "rb"),
                                                fclose);
  require(static_cast<bool>(file), "cannot open oracle.rows");
  Hits hits(work.query_count);
  for (uint32_t q = 0; q < work.query_count; ++q) {
    for (uint32_t i = 0; i < work.queries[q].hits; ++i) {
      uint32_t query, group, row;
      require(bw_u32(file.get(), &query) && query == q &&
                  bw_u32(file.get(), &group) && group < work.groups &&
                  bw_u32(file.get(), &row) && row < work.rows[group],
              "invalid oracle.rows record");
      auto &found = hits[q];
      require(found.empty() || found.back() < Hit{group, row},
              "unordered oracle.rows");
      found.emplace_back(group, row);
    }
  }
  require(std::fgetc(file.get()) == EOF && !std::ferror(file.get()),
          "oracle.rows has trailing data");
  return hits;
}

std::string_view key(const bw_term &term) { return {term.key, term.size}; }

std::string_view view(parquet::ByteArray value) {
  return {value.len ? reinterpret_cast<const char *>(value.ptr) : "",
          value.len};
}

bool matches(std::string_view value, const bw_term &term) {
  return term.predicate == FIDX_EQ
             ? value == key(term)
             : value.size() >= term.size &&
                   value.substr(0, term.size) == key(term);
}

struct Metrics {
  uint64_t bytes = 0, ranges = 0, data_pages = 0, dictionary_reads = 0;
  uint64_t dictionary_rejects = 0, sidecar_bytes = 0, index_groups = 0,
           fallback_groups = 0, header_chunks = 0;
};

struct Range {
  int64_t start, size;
};
struct Page {
  Range range;
  uint32_t first, end;
  bool dictionary;
};
struct Chunk {
  const parquet::ColumnDescriptor *descriptor = nullptr;
  parquet::Compression::type codec{};
  Range range{}, dictionary{};
  int64_t first_data = 0;
  uint32_t rows = 0;
  std::vector<Page> data;
  uint64_t encoded_pages = 0;
  bool all_encoded_pages_dictionary = true;
  bool dictionary_only = false;
};

bool dictEncoding(Encoding::type enc) {
  return enc == Encoding::PLAIN_DICTIONARY || enc == Encoding::RLE_DICTIONARY;
}

Buffer read(File &file, Range range, Metrics &io) {
  ++io.ranges;
  io.bytes += static_cast<uint64_t>(range.size);
  auto buf = unwrap(file.ReadAt(range.start, range.size));
  require(buf->size() == range.size, "truncated compressed range");
  return buf;
}

std::unique_ptr<parquet::PageReader>
pager(const std::shared_ptr<arrow::io::BufferReader> &input, const Chunk &chunk,
      uint32_t rows) {
  parquet::ReaderProperties props;
  props.set_page_checksum_verification(true);
  return parquet::PageReader::Open(input, rows, chunk.codec, props
#if ARROW_VERSION_MAJOR >= 25
                                   ,
                                   *chunk.descriptor
#endif
  );
}

/* PageReader peeks before consuming the header. The data page filter exposes
 * its row count and can advance over the compressed payload. */
class HeaderReader final : public arrow::io::BufferReader {
public:
  explicit HeaderReader(const Buffer &buf) : BufferReader(buf) {}
  int64_t pageStart() const { return page_start_; }

protected:
  arrow::Result<std::string_view> DoPeek(int64_t size) override {
    ARROW_ASSIGN_OR_RAISE(page_start_, DoTell());
    return BufferReader::DoPeek(size);
  }

private:
  int64_t page_start_ = -1;
};

bool pageHeaders(const Buffer &buf, Chunk &chunk) {
  auto input = std::make_shared<HeaderReader>(buf);
  auto reader = pager(input, chunk, chunk.rows);
  uint32_t row = 0;
  std::vector<Page> pages;
  Range dictionary{};
  bool valid = true;
  reader->set_data_page_filter([&](const parquet::DataPageStats &stats) {
    int64_t start = input->pageStart();
    if (start < 0 || start >= chunk.range.size || stats.num_values <= 0 ||
        static_cast<uint32_t>(stats.num_values) > chunk.rows - row ||
        (stats.num_rows && *stats.num_rows != stats.num_values) ||
        (pages.empty() ? chunk.range.start + start != chunk.first_data
                       : start <= pages.back().range.start)) {
      valid = false;
      return true;
    }
    if (!pages.empty())
      pages.back().range.size = start - pages.back().range.start;
    uint32_t end = row + static_cast<uint32_t>(stats.num_values);
    pages.push_back({{start, 0}, row, end, dictionary.size > 0});
    row = end;
    return true;
  });
  while (auto page = reader->NextPage()) {
    if (page->type() != parquet::PageType::DICTIONARY_PAGE || !pages.empty() ||
        input->pageStart() != 0 || dictionary.size)
      return false;
    dictionary = {chunk.range.start, unwrap(input->Tell())};
    if (dictionary.size != chunk.first_data - chunk.range.start)
      return false;
  }
  int64_t end = unwrap(input->Tell());
  if (!valid || row != chunk.rows || pages.empty() ||
      (chunk.encoded_pages && pages.size() != chunk.encoded_pages) ||
      end != chunk.range.size || end <= pages.back().range.start)
    return false;
  pages.back().range.size = end - pages.back().range.start;
  for (auto &page : pages)
    page.range.start += chunk.range.start;
  chunk.data = std::move(pages);
  chunk.dictionary = dictionary;
  chunk.dictionary_only = dictionary.size && chunk.all_encoded_pages_dictionary;
  return true;
}

void pageMap(File &file, Chunk &chunk, Metrics &io) {
  auto buf = read(file, chunk.range, io);
  if ((chunk.first_data == chunk.range.start || chunk.encoded_pages) &&
      pageHeaders(buf, chunk)) {
    io.data_pages += chunk.data.size();
    ++io.header_chunks;
    return;
  }
  auto input = std::make_shared<arrow::io::BufferReader>(buf);
  auto reader = pager(input, chunk, chunk.rows);
  uint32_t row = 0;
  int64_t start = 0;
  while (auto page = reader->NextPage()) {
    int64_t end = unwrap(input->Tell());
    require(start < end && end <= chunk.range.size, "invalid page offsets");
    Range range{chunk.range.start + start, end - start};
    if (page->type() == parquet::PageType::DICTIONARY_PAGE) {
      require(!start && !chunk.dictionary.size,
              "unexpected dictionary position");
      chunk.dictionary = range;
    } else {
      require(page->type() == parquet::PageType::DATA_PAGE ||
                  page->type() == parquet::PageType::DATA_PAGE_V2,
              "unsupported Parquet page");
      auto &data = static_cast<const parquet::DataPage &>(*page);
      require(data.num_values() > 0 &&
                  static_cast<uint32_t>(data.num_values()) <= chunk.rows - row,
              "invalid data page row count");
      uint32_t next = row + static_cast<uint32_t>(data.num_values());
      chunk.data.push_back({range, row, next, dictEncoding(data.encoding())});
      row = next;
      ++io.data_pages;
    }
    start = end;
  }
  require(row == chunk.rows, "page map does not cover row group");
  chunk.dictionary_only =
      chunk.dictionary.size &&
      std::all_of(chunk.data.begin(), chunk.data.end(),
                  [](const Page &p) { return p.dictionary; });
}

using ColumnSet = std::array<bool, BW_COLS>;
using Chunks = std::vector<std::array<Chunk, BW_COLS>>;

Chunks chunksFor(const parquet::FileMetaData &meta, int64_t file_size,
                 const bw_workload &work, const ColumnSet &used) {
  require(meta.num_row_groups() == static_cast<int>(work.groups),
          "row group count mismatch");
  std::array<int, BW_COLS> ordinals;
  ordinals.fill(-1);
  for (int i = 0; i < meta.num_columns(); ++i) {
    const auto *descr = meta.schema()->Column(i);
    for (unsigned col = 0; col < BW_COLS; ++col) {
      if (!used[col] || descr->path()->ToDotString() != bw_names[col])
        continue;
      require(ordinals[col] < 0 &&
                  descr->physical_type() == parquet::Type::BYTE_ARRAY &&
                  descr->max_repetition_level() == 0 &&
                  descr->max_definition_level() <= 1,
              "benchmark requires flat, unique BYTE_ARRAY columns");
      ordinals[col] = i;
    }
  }
  Chunks chunks(work.groups);
  for (uint32_t g = 0; g < work.groups; ++g) {
    auto group = meta.RowGroup(static_cast<int>(g));
    require(group->num_rows() == work.rows[g], "row group size mismatch");
    for (unsigned col = 0; col < BW_COLS; ++col) {
      if (!used[col])
        continue;
      int ordinal = ordinals[col];
      require(ordinal >= 0, "workload column missing from Parquet file");
      auto column = group->ColumnChunk(ordinal);
      int64_t start = column->has_dictionary_page()
                          ? column->dictionary_page_offset()
                          : column->data_page_offset();
      int64_t size = column->total_compressed_size();
      require(start >= 4 && size >= 0 && start <= file_size &&
                  size <= file_size - start &&
                  column->num_values() == work.rows[g] &&
                  column->file_path().empty(),
              "invalid or external Parquet column chunk");
      chunks[g][col].descriptor = meta.schema()->Column(ordinal);
      chunks[g][col].codec = column->compression();
      chunks[g][col].range = {start, size};
      chunks[g][col].rows = work.rows[g];
      chunks[g][col].first_data = column->data_page_offset();
      for (auto &stats : column->encoding_stats()) {
        if ((stats.page_type == parquet::PageType::DATA_PAGE ||
             stats.page_type == parquet::PageType::DATA_PAGE_V2) &&
            stats.count > 0) {
          chunks[g][col].encoded_pages += static_cast<uint32_t>(stats.count);
          chunks[g][col].all_encoded_pages_dictionary &=
              dictEncoding(stats.encoding);
        }
      }
    }
  }
  return chunks;
}

template <class Visit>
void visitValues(const Buffer &buf, const Chunk &chunk, uint32_t rows,
                 Visit visit) {
  auto input = std::make_shared<arrow::io::BufferReader>(buf);
  auto reader =
      parquet::ColumnReader::Make(chunk.descriptor, pager(input, chunk, rows));
  auto &column = static_cast<Column &>(*reader);
  const int16_t kValid = chunk.descriptor->max_definition_level();
  int16_t defs[1024];
  parquet::ByteArray values[1024];
  for (uint32_t row = 0; row < rows;) {
    int64_t read_values;
    int64_t n = column.ReadBatch(std::min<uint32_t>(1024, rows - row),
                                 kValid ? defs : nullptr, nullptr, values,
                                 &read_values);
    require(n > 0 && n <= rows - row && read_values >= 0 && read_values <= n,
            "invalid value batch");
    int64_t value = 0;
    for (int64_t i = 0; i < n; ++i, ++row)
      if (!kValid || defs[i] == kValid) {
        require(value < read_values, "definition level count mismatch");
        visit(row, view(values[value++]));
      }
    require(value == read_values, "value count mismatch");
  }
}

template <class Visit>
void visitDictionary(File &file, const Chunk &chunk, Metrics &io, Visit visit) {
  ++io.dictionary_reads;
  auto buf = read(file, chunk.dictionary, io);
  auto input = std::make_shared<arrow::io::BufferReader>(buf);
  auto reader = pager(input, chunk, chunk.rows);
  auto page = reader->NextPage();
  require(page && page->type() == parquet::PageType::DICTIONARY_PAGE,
          "dictionary has unexpected page type");
  auto &dict = static_cast<const parquet::DictionaryPage &>(*page);
  require(dict.encoding() == Encoding::PLAIN ||
              dict.encoding() == Encoding::PLAIN_DICTIONARY,
          "unsupported dictionary encoding");
  auto decoder =
      parquet::MakeTypedDecoder<Binary>(Encoding::PLAIN, chunk.descriptor);
  decoder->SetData(dict.num_values(), dict.data(), dict.size());
  for (int remaining = dict.num_values(); remaining > 0;) {
    parquet::ByteArray values[1024];
    int count = std::min(remaining, 1024);
    require(decoder->Decode(values, count) == count, "truncated dictionary");
    for (int i = 0; i < count; ++i)
      visit(view(values[i]));
    remaining -= count;
  }
}

void appendRange(std::vector<Range> &ranges, Range next) {
  if (!ranges.empty() && ranges.back().start + ranges.back().size == next.start)
    ranges.back().size += next.size;
  else
    ranges.push_back(next);
}

Buffer gather(File &file, const std::vector<Range> &ranges, Metrics &io) {
  require(!ranges.empty(), "no compressed ranges selected");
  if (ranges.size() == 1)
    return read(file, ranges.front(), io);
  int64_t size = 0;
  for (auto range : ranges)
    size += range.size;
  auto joined = unwrap(arrow::AllocateBuffer(size));
  auto *out = joined->mutable_data();
  for (auto range : ranges) {
    ++io.ranges;
    io.bytes += static_cast<uint64_t>(range.size);
    require(unwrap(file.ReadAt(range.start, range.size, out)) == range.size,
            "truncated compressed range");
    out += range.size;
  }
  return Buffer(std::move(joined));
}

struct Selection {
  Rows rows;
  bool all = false;
  bool active() const { return all || !rows.empty(); }
};

struct Probe {
  const bw_term *term;
  Selection *selection;
  Rows::const_iterator cursor;
  Rows kept;
  bool enabled;
};

/* Refine a whole row group's active predicates for this column together.
 * Union the page selections before I/O; dispatch exact string matches back
 * to the individual candidate sets after each page is decoded. */
void refine(File &file, const Chunk &chunk, std::vector<Probe> &probes,
            Metrics &io) {
  std::unordered_map<std::string_view, std::vector<size_t>> exact;
  std::vector<size_t> prefixes;
  for (size_t i = 0; i < probes.size(); ++i) {
    auto &term = *probes[i].term;
    if (term.predicate == FIDX_EQ)
      exact[key(term)].push_back(i);
    else
      prefixes.push_back(i);
  }
  auto dispatch = [&](std::string_view value, auto accept) {
    auto found = exact.find(value);
    if (found != exact.end())
      for (auto i : found->second)
        accept(probes[i]);
    for (auto i : prefixes)
      if (matches(value, *probes[i].term))
        accept(probes[i]);
  };
  if (chunk.dictionary_only) {
    for (auto &probe : probes)
      probe.enabled = false;
    visitDictionary(file, chunk, io, [&](std::string_view value) {
      dispatch(value, [](Probe &probe) { probe.enabled = true; });
    });
    for (const auto &probe : probes)
      io.dictionary_rejects += !probe.enabled;
  }
  std::vector<bool> needed(chunk.data.size());
  for (const auto &probe : probes) {
    if (!probe.enabled)
      continue;
    if (probe.selection->all) {
      std::fill(needed.begin(), needed.end(), true);
      break;
    }
    auto &candidates = std::as_const(probe.selection->rows);
    auto at = candidates.begin();
    for (size_t p = 0; p < chunk.data.size() && at != candidates.end(); ++p) {
      auto &page = chunk.data[p];
      if (*at >= page.end)
        continue;
      require(*at >= page.first, "candidate lies outside page map");
      needed[p] = true;
      at = std::lower_bound(at, candidates.end(), page.end);
    }
    require(at == candidates.end(), "candidate lies outside row group");
  }
  std::vector<const Page *> pages;
  bool dictionary = false;
  uint32_t selected_rows = 0;
  for (size_t p = 0; p < needed.size(); ++p) {
    if (!needed[p])
      continue;
    auto &page = chunk.data[p];
    pages.push_back(&page);
    dictionary |= page.dictionary;
    selected_rows += page.end - page.first;
  }
  if (!pages.empty()) {
    std::vector<Range> ranges;
    if (dictionary) {
      require(chunk.dictionary.size > 0, "missing dictionary page");
      appendRange(ranges, chunk.dictionary);
    }
    for (const Page *page : pages)
      appendRange(ranges, page->range);
    io.data_pages += pages.size();
    auto buf = gather(file, ranges, io);
    auto current = pages.begin();
    uint32_t end = (*current)->end - (*current)->first;
    visitValues(buf, chunk, selected_rows,
                [&](uint32_t local, std::string_view value) {
                  while (local >= end) {
                    ++current;
                    end += (*current)->end - (*current)->first;
                  }
                  uint32_t row = (*current)->end - (end - local);
                  dispatch(value, [&](Probe &probe) {
                    if (!probe.enabled)
                      return;
                    if (probe.selection->all) {
                      probe.kept.push_back(row);
                      return;
                    }
                    auto last = probe.selection->rows.cend();
                    if (probe.cursor != last && *probe.cursor < row)
                      probe.cursor = std::lower_bound(probe.cursor, last, row);
                    if (probe.cursor != last && *probe.cursor == row) {
                      probe.kept.push_back(row);
                      ++probe.cursor;
                    }
                  });
                });
  }
  for (auto &probe : probes) {
    probe.selection->all = false;
    probe.selection->rows = std::move(probe.kept);
  }
}

struct Workload : bw_workload {
  explicit Workload(const std::string &path) {
    require(bw_load(path.c_str(), this) != 0, "cannot load workload.bin");
    if (!query_count) {
      bw_free(this);
      throw std::runtime_error("empty workload");
    }
  }
  ~Workload() { bw_free(this); }
  Workload(const Workload &) = delete;
  Workload &operator=(const Workload &) = delete;
};

using Reader = std::unique_ptr<fidx_reader, decltype(&fidx_reader_close)>;

Hits indexed(File &file, const Chunks &chunks, const bw_workload &work,
             const ColumnSet &used, const std::string &sidecars, bool cold,
             Metrics &io) {
  std::vector<Reader> readers;
  for (unsigned col = 0; col < BW_COLS; ++col) {
    fidx_reader *raw = nullptr;
    if (used[col]) {
      auto path = sidecars + "/" + bw_names[col] + ".fidx";
      if (cold)
        require(bw_evict(path.c_str()) != 0, "sidecar eviction advice failed");
      check(fidx_reader_open(&raw, path.c_str(), work.source, bw_names[col]));
    }
    readers.emplace_back(raw, fidx_reader_close);
  }
  fidx_scratch *raw = nullptr;
  check(fidx_scratch_open(&raw));
  std::unique_ptr<fidx_scratch, decltype(&fidx_scratch_close)> scratch(
      raw, fidx_scratch_close);
  check(fidx_scratch_reserve(
      raw, *std::max_element(work.rows, work.rows + work.groups), BW_COLS));
  Hits hits(work.query_count);
  for (uint32_t g = 0; g < work.groups; ++g) {
    std::vector<Selection> candidates(work.query_count);
    for (uint32_t q = 0; q < work.query_count; ++q) {
      auto &query = std::as_const(work.queries[q]);
      fidx_term terms[BW_COLS];
      for (unsigned t = 0; t < query.count; ++t) {
        auto &term = query.terms[t];
        terms[t] = {readers[term.column].get(),
                    static_cast<fidx_predicate>(term.predicate), term.key,
                    term.size};
      }
      fidx_rows result;
      auto status =
          fidx_and_into(g, work.rows[g], terms, query.count, raw, &result);
      if (status == FIDX_OK) {
        ++io.index_groups;
        if (result.count)
          candidates[q].rows.assign(result.rows, result.rows + result.count);
      } else {
        require(status == FIDX_UNAVAILABLE || status == FIDX_CORRUPT,
                fidx_status_string(status));
        ++io.fallback_groups;
        candidates[q].all = work.rows[g] != 0;
      }
    }
    std::array<unsigned, BW_COLS> order{};
    std::iota(order.begin(), order.end(), 0u);
    std::stable_partition(order.begin(), order.end(), [&](unsigned col) {
      return chunks[g][col].dictionary_only;
    });
    for (auto col : order) {
      std::vector<Probe> probes;
      for (uint32_t q = 0; q < work.query_count; ++q) {
        auto &selection = candidates[q];
        if (!selection.active())
          continue;
        auto &query = std::as_const(work.queries[q]);
        for (uint32_t t = 0; t < query.count; ++t) {
          auto &term = query.terms[t];
          if (term.column == col)
            probes.push_back(
                {&term, &selection, selection.rows.cbegin(), {}, true});
        }
      }
      if (!probes.empty())
        refine(file, chunks[g][col], probes, io);
    }
    for (uint32_t q = 0; q < work.query_count; ++q)
      for (auto row : candidates[q].rows)
        hits[q].emplace_back(g, row);
  }
  for (const auto &r : readers)
    if (r)
      io.sidecar_bytes += fidx_reader_io_stats(r.get()).bytes_read;
  return hits;
}

/* Batch scan reads each referenced column to completion once, independent of
 * the sidecars and derived page map. Equality dispatch is shared across
 * queries. */
Hits fullScan(File &file, const Chunks &chunks, const bw_workload &work,
              Metrics &io) {
  using TermRows = std::array<Rows, BW_COLS>;
  using Slot = std::pair<uint32_t, uint32_t>;
  std::array<std::unordered_map<std::string_view, std::vector<Slot>>, BW_COLS>
      exact;
  std::array<std::vector<Slot>, BW_COLS> prefixes;
  for (uint32_t q = 0; q < work.query_count; ++q)
    for (uint32_t t = 0; t < work.queries[q].count; ++t) {
      auto &term = std::as_const(work.queries[q].terms[t]);
      if (term.predicate == FIDX_EQ)
        exact[term.column][key(term)].emplace_back(q, t);
      else
        prefixes[term.column].emplace_back(q, t);
    }
  Hits hits(work.query_count);
  for (uint32_t g = 0; g < work.groups; ++g) {
    std::vector<TermRows> matched(work.query_count);
    for (unsigned col = 0; col < BW_COLS; ++col) {
      if (exact[col].empty() && prefixes[col].empty())
        continue;
      auto &chunk = chunks[g][col];
      if (!chunk.rows)
        continue;
      visitValues(
          read(file, chunk.range, io), chunk, chunk.rows,
          [&](uint32_t row, std::string_view value) {
            auto found = exact[col].find(value);
            if (found != exact[col].end())
              for (auto slot : found->second)
                matched[slot.first][slot.second].push_back(row);
            for (auto slot : prefixes[col])
              if (matches(value, work.queries[slot.first].terms[slot.second]))
                matched[slot.first][slot.second].push_back(row);
          });
    }
    for (uint32_t q = 0; q < work.query_count; ++q) {
      auto candidates = std::move(matched[q][0]);
      Rows kept;
      for (uint32_t t = 1; t < work.queries[q].count && !candidates.empty();
           ++t) {
        auto &other = matched[q][t];
        std::set_intersection(candidates.begin(), candidates.end(),
                              other.begin(), other.end(),
                              std::back_inserter(kept));
        candidates.swap(kept);
        kept.clear();
      }
      for (auto row : candidates)
        hits[q].emplace_back(g, row);
    }
  }
  return hits;
}
} // namespace

int main(int argc, char **argv) try {
  require(argc == 4 || argc == 5, "usage: fidx-parquet-replay PARQUET "
                                  "WORKLOAD_DIR SIDECARS [both|scan|indexed]");
  std::string_view mode = argc == 5 ? argv[4] : "both";
  require(mode == "both" || mode == "scan" || mode == "indexed",
          "invalid replay mode");
  std::string workload_dir = argv[2];
  Workload work(workload_dir + "/workload.bin");
  auto oracle = readOracle(workload_dir + "/oracle.rows", work);
  auto file = unwrap(File::Open(argv[1]));
  int64_t size = unwrap(file->GetSize());
  auto start = Clock::now();
  sourceCheck(*file, size, work);
  double source_s = seconds(start);
  auto parquet_file = parquet::ParquetFileReader::Open(file);
  ColumnSet used{};
  for (uint32_t q = 0; q < work.query_count; ++q)
    for (uint32_t t = 0; t < work.queries[q].count; ++t)
      used[work.queries[q].terms[t].column] = true;
  auto chunks = chunksFor(*parquet_file->metadata(), size, work, used);
  auto digest = resultDigest(oracle);
  size_t matches_count = 0;
  for (const auto &rows : oracle)
    matches_count += rows.size();
  std::cout << "{\"phase\":\"source\",\"sha256_s\":" << source_s
            << ",\"file_bytes\":" << size << ",\"groups\":" << work.groups
            << ",\"queries\":" << work.query_count << "}\n"
            << std::flush;
  for (bool use_index : {false, true}) {
    if (mode == (use_index ? "scan" : "indexed"))
      continue;
    if (use_index) {
      require(bw_evict(argv[1]) != 0, "Parquet eviction advice failed");
      Metrics prep;
      auto disk = storageBytes();
      start = Clock::now();
      for (auto &group : chunks)
        for (auto &chunk : group)
          if (chunk.rows)
            pageMap(*file, chunk, prep);
      std::cout << "{\"phase\":\"page_map\",\"elapsed_s\":" << seconds(start)
                << ",\"parquet_bytes\":" << prep.bytes
                << ",\"kernel_bytes\":" << readDelta(disk, storageBytes())
                << ",\"ranges\":" << prep.ranges
                << ",\"header_chunks\":" << prep.header_chunks
                << ",\"data_pages\":" << prep.data_pages << "}\n"
                << std::flush;
    }
    for (bool cold : {true, false}) {
      if (cold)
        require(bw_evict(argv[1]) != 0, "Parquet eviction advice failed");
      Metrics io;
      auto disk = storageBytes();
      start = Clock::now();
      auto hits = use_index
                      ? indexed(*file, chunks, work, used, argv[3], cold, io)
                      : fullScan(*file, chunks, work, io);
      double elapsed = seconds(start);
      auto kernel = readDelta(disk, storageBytes());
      auto actual = resultDigest(hits);
      require(hits == oracle && actual == digest,
              "result_digest disagrees with full-scan oracle");
      std::cout << "{\"phase\":\"" << (use_index ? "indexed" : "full_scan")
                << "\",\"cache\":\"" << (cold ? "cold" : "warm")
                << "\",\"elapsed_s\":" << elapsed
                << ",\"parquet_bytes\":" << io.bytes
                << ",\"kernel_bytes\":" << kernel << ",\"ranges\":" << io.ranges
                << ",\"data_pages\":" << io.data_pages
                << ",\"dictionary_reads\":" << io.dictionary_reads
                << ",\"dictionary_rejects\":" << io.dictionary_rejects
                << ",\"sidecar_bytes\":" << io.sidecar_bytes
                << ",\"indexed_groups\":" << io.index_groups
                << ",\"fallback_groups\":" << io.fallback_groups
                << ",\"matches\":" << matches_count << ",\"result_digest\":\""
                << actual << "\"}\n"
                << std::flush;
    }
  }
  return 0;
} catch (const std::exception &error) {
  std::cerr << "fidx-parquet-replay: " << error.what() << '\n';
  return 1;
}
