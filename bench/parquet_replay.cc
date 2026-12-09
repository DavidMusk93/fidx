#include "workload.h"

#include <arrow/io/file.h>
#include <arrow/io/memory.h>
#include <arrow/util/config.h>
#include <openssl/evp.h>
#include <parquet/column_page.h>
#include <parquet/column_reader.h>
#include <parquet/encoding.h>
#include <parquet/file_reader.h>
#ifdef FIDX_TIDE_ARROW8
#include <parquet/page_index.h>
#endif

#include <algorithm>
#include <array>
#include <charconv>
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
#include <sys/stat.h>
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

uint64_t fromLe(const uint8_t *data, unsigned width) {
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value |= uint64_t{data[i]} << (8 * i);
  return value;
}

void toLe(uint8_t *data, uint64_t value, unsigned width) {
  for (unsigned i = 0; i < width; ++i)
    data[i] = static_cast<uint8_t>(value >> (8 * i));
}

struct Footer {
  int64_t start;
  Buffer buffer;
  uint32_t length;
  uint64_t bytes;
  unsigned reads;

  const uint8_t *data() const {
    return buffer->data() + buffer->size() - length - 8;
  }

  Bytes identity(int64_t size) const {
    uint8_t wire[8];
    toLe(wire, static_cast<uint64_t>(size), sizeof(wire));
    Digest hash;
    hash.add(wire, sizeof(wire));
    hash.add(data(), static_cast<size_t>(length) + 4);
    return hash.finish();
  }

  std::shared_ptr<parquet::FileMetaData> metadata() const {
    uint32_t consumed = length;
    auto meta = parquet::FileMetaData::Make(data(), &consumed);
    require(consumed == length, "Parquet footer length mismatch");
    return meta;
  }
};

Footer readFooter(File &file, int64_t size) {
  require(size >= 12, "Parquet file is too short");
  const auto kWindow = std::min<int64_t>(64 * 1024, size);
  auto buf = unwrap(file.ReadAt(size - kWindow, kWindow));
  require(buf->size() == kWindow, "truncated Parquet tail");
  const uint8_t *tail = buf->data() + kWindow - 8;
  require(!std::memcmp(tail + 4, "PAR1", 4), "invalid Parquet footer magic");
  auto length = static_cast<uint32_t>(fromLe(tail, 4));
  const int64_t kExtent = int64_t{length} + 8;
  require(length && kExtent <= size - 4, "invalid Parquet footer length");
  if (kExtent <= kWindow)
    return {size - kExtent, std::move(buf), length, uint64_t(kWindow), 1};
  buf = unwrap(file.ReadAt(size - kExtent, kExtent));
  require(buf->size() == kExtent && fromLe(buf->data() + length, 4) == length &&
              !std::memcmp(buf->data() + length + 4, "PAR1", 4),
          "Parquet footer changed during read");
  return {size - kExtent, std::move(buf), length, uint64_t(kWindow + kExtent),
          2};
}

std::string resultDigest(const Hits &hits, uint32_t first_query) {
  Digest hash;
  for (uint32_t q = 0; q < hits.size(); ++q) {
    for (auto hit : hits[q]) {
      uint8_t wire[12];
      const uint32_t fields[] = {first_query + q, hit.first, hit.second};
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
  uint64_t dictionary_rejects = 0, index_groups = 0, fallback_groups = 0,
           candidates = 0;
  uint64_t empty_selections = 0, decoded_rows = 0;
  double reader_open_s = 0, lookup_s = 0, map_decode_s = 0, parquet_s = 0;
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
  int ordinal = -1;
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
#ifdef FIDX_TIDE_ARROW8
  return parquet::PageReader::Open(input, rows, chunk.codec);
#else
  parquet::ReaderProperties props;
#if ARROW_VERSION_MAJOR >= 16
  props.set_page_checksum_verification(true);
#endif
  return parquet::PageReader::Open(input, rows, chunk.codec, props
#if ARROW_VERSION_MAJOR >= 25
                                   ,
                                   *chunk.descriptor
#endif
  );
#endif
}

/* PageReader peeks before consuming the header. Remember that position
 * even when Arrow reads the header at a larger peek size. */
class HeaderReader final : public arrow::io::BufferReader {
public:
  explicit HeaderReader(const Buffer &buf) : BufferReader(buf) {}
  int64_t pageStart() const { return page_start_; }

protected:
  auto DoPeek(int64_t size) -> decltype(
      std::declval<arrow::io::BufferReader &>().Peek(size)) override {
    ARROW_ASSIGN_OR_RAISE(page_start_, DoTell());
    return BufferReader::DoPeek(size);
  }

private:
  int64_t page_start_ = -1;
};

class RecordingReader final : public parquet::PageReader {
public:
  RecordingReader(const Buffer &buf, Chunk &chunk)
      : input_(std::make_shared<HeaderReader>(buf)),
        reader_(pager(input_, chunk, chunk.rows)), chunk_(chunk) {}

  void set_max_page_header_size(uint32_t size) override {
    reader_->set_max_page_header_size(size);
  }

#ifdef FIDX_TIDE_ARROW8
  bool Eof() override { return reader_->Eof(); }
  bool is_aligned() override { return reader_->is_aligned(); }
  std::shared_ptr<parquet::Page>
  NextPage(int64_t, const std::shared_ptr<parquet::SelectContext> &selection,
           int64_t *skip_values, int64_t *revert_values) override {
    require(!selection,
            "page recording requires an unselected sequential read");
    if (skip_values)
      *skip_values = 0;
    if (revert_values)
      *revert_values = 0;
    return NextPage();
  }
#endif

  std::shared_ptr<parquet::Page> NextPage() override {
    auto page = reader_->NextPage();
    if (page) {
      int64_t start = input_->pageStart();
      int64_t end = unwrap(input_->Tell());
      require(start == end_ && start < end && end <= chunk_.range.size,
              "invalid Parquet page offsets");
      end_ = end;
      Range range{chunk_.range.start + start, end - start};
      if (page->type() == parquet::PageType::DICTIONARY_PAGE) {
        require(!start && range.start + range.size == chunk_.first_data,
                "unexpected dictionary position");
        chunk_.dictionary = range;
        return page;
      }
      require(page->type() == parquet::PageType::DATA_PAGE ||
                  page->type() == parquet::PageType::DATA_PAGE_V2,
              "unsupported Parquet page");
      auto &data = static_cast<const parquet::DataPage &>(*page);
      require(data.num_values() > 0 &&
                  static_cast<uint32_t>(data.num_values()) <=
                      chunk_.rows - row_ &&
                  (page->type() != parquet::PageType::DATA_PAGE_V2 ||
                   static_cast<const parquet::DataPageV2 &>(data).num_rows() ==
                       data.num_values()) &&
                  (row_ || range.start == chunk_.first_data),
              "invalid data page row count or offset");
      uint32_t next = row_ + static_cast<uint32_t>(data.num_values());
      bool dictionary = dictEncoding(data.encoding());
      require(!dictionary || chunk_.dictionary.size, "missing dictionary");
      chunk_.data.push_back({range, row_, next, dictionary});
      row_ = next;
      return page;
    }
    return page;
  }

private:
  std::shared_ptr<HeaderReader> input_;
  std::unique_ptr<parquet::PageReader> reader_;
  Chunk &chunk_;
  int64_t end_ = 0;
  uint32_t row_ = 0;
};

using ColumnSet = std::array<bool, BW_COLS>;
using Chunks = std::vector<std::array<Chunk, BW_COLS>>;
using Block = std::unique_ptr<fidx_file, decltype(&fidx_close)>;

constexpr size_t kMapHeader = 16;
constexpr size_t kMapEntry = 32;
constexpr size_t kPageEntry = 24;

size_t directoryEnd(uint32_t groups, uint32_t columns) {
  return kMapHeader + kMapEntry * size_t{groups} * columns;
}

size_t entryOffset(uint32_t group, unsigned column, uint32_t columns) {
  return kMapHeader + (size_t{group} * columns + column) * kMapEntry;
}

void appendChunk(std::vector<uint8_t> &map, uint32_t group, unsigned col,
                 const Chunk &chunk) {
  const size_t kOffset = map.size();
  auto *entry = map.data() +
                entryOffset(group, col,
                            static_cast<uint32_t>(fromLe(map.data() + 12, 4)));
  const int64_t kEnd = chunk.data.empty() ? chunk.range.start
                                          : chunk.data.back().range.start +
                                                chunk.data.back().range.size;
  require(kEnd == chunk.range.start + chunk.range.size &&
              (chunk.data.empty() ? !chunk.rows
                                  : chunk.data.back().end == chunk.rows),
          "Parquet pages do not cover the chunk");
  require(chunk.dictionary.size <= UINT32_MAX, "dictionary page too large");
  toLe(entry, chunk.dictionary.start, 8);
  toLe(entry + 8, chunk.dictionary.size, 4);
  toLe(entry + 12, chunk.data.size(), 4);
  toLe(entry + 16, kOffset, 8);
  toLe(entry + 24, chunk.ordinal, 4);
  bool dictionary_only =
      chunk.dictionary.size &&
      std::all_of(chunk.data.begin(), chunk.data.end(),
                  [](const Page &p) { return p.dictionary; });
  toLe(entry + 28, dictionary_only, 4);
  map.resize(kOffset + chunk.data.size() * kPageEntry);
  auto *out = map.data() + kOffset;
  for (const auto &page : chunk.data) {
    require(page.range.size <= UINT32_MAX, "data page too large");
    toLe(out, page.range.start, 8);
    toLe(out + 8, page.range.size, 4);
    toLe(out + 12, page.first, 4);
    toLe(out + 16, page.end - page.first, 4);
    toLe(out + 20, page.dictionary, 4);
    out += kPageEntry;
  }
}

class PageMap {
public:
  PageMap(const fidx_file *block, uint32_t groups, uint32_t columns)
      : first_page_(directoryEnd(groups, columns)), columns_(columns) {
    require(fidx_page_map_copy(block, nullptr, 0, &size_) == FIDX_NOMEM &&
                size_ >= first_page_,
            "missing Parquet page map");
    bytes_.reset(new uint8_t[size_]);
    check(fidx_page_map_copy(block, bytes_.get(), size_, &size_));
    const auto *data = bytes_.get();
    require(size_ >= first_page_ && !std::memcmp(data, "PMAP", 4) &&
                fromLe(data + 4, 4) == 1 && fromLe(data + 8, 4) == groups &&
                fromLe(data + 12, 4) == columns_,
            "invalid Parquet page map directory");
  }

  size_t size() const { return size_; }

  bool dictionaryOnly(uint32_t group, unsigned col) const {
    return fromLe(bytes_.get() + entryOffset(group, col, columns_) + 28, 4) ==
           1;
  }

  Chunk load(uint32_t group, unsigned col, const Chunk &metadata) const {
    Chunk chunk = metadata;
    const auto *data = bytes_.get();
    const auto *entry = data + entryOffset(group, col, columns_);
    uint64_t dictionary = fromLe(entry, 8), dict_size = fromLe(entry + 8, 4);
    uint64_t count = fromLe(entry + 12, 4), offset = fromLe(entry + 16, 8);
    uint64_t flags = fromLe(entry + 28, 4);
    require(fromLe(entry + 24, 4) == static_cast<uint64_t>(chunk.ordinal) &&
                offset >= first_page_ && offset <= size_ &&
                count <= (size_ - offset) / kPageEntry && count <= chunk.rows &&
                flags <= 1 && (count || !chunk.rows),
            "invalid Parquet page map chunk entry");
    uint64_t next = chunk.range.start;
    const uint64_t kEnd = next + chunk.range.size;
    require(dict_size <= kEnd - next && dictionary == (dict_size ? next : 0) &&
                next + dict_size == static_cast<uint64_t>(chunk.first_data),
            "invalid mapped dictionary range");
    chunk.dictionary = {static_cast<int64_t>(dictionary),
                        static_cast<int64_t>(dict_size)};
    next += dict_size;
    uint32_t row = 0;
    bool dictionary_only = dict_size != 0;
    for (uint64_t i = 0; i < count; ++i) {
      const auto *p = data + offset + i * kPageEntry;
      uint64_t bytes = fromLe(p + 8, 4), rows = fromLe(p + 16, 4);
      uint64_t encoding = fromLe(p + 20, 4);
      require(fromLe(p, 8) == next && bytes && bytes <= kEnd - next &&
                  fromLe(p + 12, 4) == row && rows &&
                  rows <= chunk.rows - row && encoding <= 1 &&
                  (!encoding || dict_size),
              "invalid mapped data page range");
      const auto kNextRow = row + static_cast<uint32_t>(rows);
      chunk.data.push_back(
          {{static_cast<int64_t>(next), static_cast<int64_t>(bytes)},
           row,
           kNextRow,
           encoding != 0});
      row = kNextRow;
      next += bytes;
      dictionary_only &= encoding != 0;
    }
    require(next == kEnd && row == chunk.rows &&
                dictionary_only == (flags != 0),
            "mapped pages do not cover the chunk");
    chunk.dictionary_only = dictionary_only;
    return chunk;
  }

private:
  std::unique_ptr<uint8_t[]> bytes_;
  size_t size_ = 0;
  size_t first_page_;
  uint32_t columns_;
};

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
                  column->data_page_offset() >= start &&
                  column->data_page_offset() <= start + size &&
                  column->num_values() == work.rows[g] &&
                  column->file_path().empty(),
              "invalid or external Parquet column chunk");
      chunks[g][col].descriptor = meta.schema()->Column(ordinal);
      chunks[g][col].codec = column->compression();
      chunks[g][col].range = {start, size};
      chunks[g][col].rows = work.rows[g];
      chunks[g][col].first_data = column->data_page_offset();
      chunks[g][col].ordinal = ordinal;
    }
  }
  return chunks;
}

template <class Visit>
void visitColumn(std::unique_ptr<parquet::PageReader> pages, const Chunk &chunk,
                 uint32_t rows, Visit visit) {
  auto reader = parquet::ColumnReader::Make(chunk.descriptor, std::move(pages));
  auto &column = static_cast<Column &>(*reader);
  const int16_t kValid = chunk.descriptor->max_definition_level();
  int16_t defs[4096];
  parquet::ByteArray values[4096];
  for (uint32_t row = 0; row < rows;) {
    int64_t read_values;
    int64_t n = column.ReadBatch(std::min<uint32_t>(4096, rows - row),
                                 kValid ? defs : nullptr, nullptr, values,
                                 &read_values);
    require(n > 0 && n <= rows - row && read_values >= 0 && read_values <= n,
            "invalid value batch");
    if (!kValid || read_values == n) {
      for (int64_t i = 0; i < n; ++i, ++row)
        visit(row, view(values[i]));
    } else {
      int64_t value = 0;
      for (int64_t i = 0; i < n; ++i, ++row) {
        if (defs[i] == kValid) {
          require(value < read_values, "definition level count mismatch");
          visit(row, view(values[value++]));
        } else {
          visit(row, std::string_view{});
        }
      }
      require(value == read_values, "value count mismatch");
    }
  }
}

template <class Visit>
void visitValues(const Buffer &buf, const Chunk &chunk, uint32_t rows,
                 Visit visit) {
  auto input = std::make_shared<arrow::io::BufferReader>(buf);
  visitColumn(pager(input, chunk, rows), chunk, rows,
              [&](uint32_t row, std::string_view value) {
                if (value.data())
                  visit(row, value);
              });
}

template <class Visit>
Buffer visitDictionary(File &file, const Chunk &chunk, Metrics &io, Visit visit) {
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
  return buf;
}

void appendRange(std::vector<Range> &ranges, Range next) {
  if (!ranges.empty() && ranges.back().start + ranges.back().size == next.start)
    ranges.back().size += next.size;
  else
    ranges.push_back(next);
}

Buffer gather(File &file, const std::vector<Range> &ranges, Metrics &io,
              const Buffer &prefix = nullptr) {
  require(!ranges.empty(), "no compressed ranges selected");
  if (!prefix && ranges.size() == 1)
    return read(file, ranges.front(), io);
  int64_t size = prefix ? prefix->size() : 0;
  for (auto range : ranges)
    size += range.size;
  auto joined = unwrap(arrow::AllocateBuffer(size));
  auto *out = joined->mutable_data();
  if (prefix) {
    std::memcpy(out, prefix->data(), static_cast<size_t>(prefix->size()));
    out += prefix->size();
  }
  for (auto range : ranges) {
    ++io.ranges;
    io.bytes += static_cast<uint64_t>(range.size);
    require(unwrap(file.ReadAt(range.start, range.size, out)) == range.size,
            "truncated compressed range");
    out += range.size;
  }
  return Buffer(std::move(joined));
}

struct RowRange {
  uint32_t first;
  uint32_t end;
};

struct Selection {
  Rows rows;
  std::vector<RowRange> ranges;
  bool all = false;
  bool active() const { return all || !rows.empty() || !ranges.empty(); }
};

struct Probe {
  const bw_term *term;
  Selection *selection;
  Rows::const_iterator cursor;
  size_t range_cursor;
  Rows kept;
  bool enabled;
  std::vector<Hit> *direct_hits = nullptr;
  uint32_t group = 0;
  bool single_term = false;
};

/* Refine a whole row group's active predicates for this column together.
 * Union the page selections before I/O; dispatch exact string matches back
 * to the individual candidate sets after each page is decoded. */
void refine(File &file, const Chunk &chunk, std::vector<Probe> &probes,
            Metrics &io) {
  const bool single_eq =
      probes.size() == 1 && probes[0].term->predicate == FIDX_EQ;
  std::unordered_map<std::string_view, std::vector<size_t>> exact;
  std::vector<size_t> prefixes;
  uint64_t exact_len_mask = 0;
  if (!single_eq) {
    for (size_t i = 0; i < probes.size(); ++i) {
      auto &term = *probes[i].term;
      if (term.predicate == FIDX_EQ) {
        auto k = key(term);
        exact[k].push_back(i);
        exact_len_mask |= UINT64_C(1) << std::min<size_t>(k.size(), 63u);
      } else {
        prefixes.push_back(i);
      }
    }
  }
  auto dispatch = [&](std::string_view value, auto accept) {
    if ((exact_len_mask >> std::min<size_t>(value.size(), 63u)) & 1u) {
      auto found = exact.find(value);
      if (found != exact.end())
        for (auto i : found->second)
          accept(probes[i]);
    }
    for (auto i : prefixes)
      if (matches(value, *probes[i].term))
        accept(probes[i]);
  };
  Buffer dict_buf;
  bool want_dict_reject = chunk.dictionary_only && !prefixes.empty();
  if (want_dict_reject) {
    for (auto &probe : probes)
      probe.enabled = false;
    dict_buf = visitDictionary(file, chunk, io, [&](std::string_view value) {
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
    if (!probe.selection->ranges.empty()) {
      auto &ranges = std::as_const(probe.selection->ranges);
      size_t r = 0;
      for (size_t p = 0; p < chunk.data.size() && r < ranges.size(); ++p) {
        auto &page = chunk.data[p];
        while (r < ranges.size() && ranges[r].end <= page.first)
          ++r;
        if (r < ranges.size() && ranges[r].first < page.end)
          needed[p] = true;
      }
      require(ranges.back().end <= chunk.rows,
              "candidate lies outside row group");
      continue;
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
    io.decoded_rows += selected_rows;
    std::vector<Range> ranges;
    if (dictionary && !dict_buf) {
      require(chunk.dictionary.size > 0, "missing dictionary page");
      appendRange(ranges, chunk.dictionary);
    }
    for (const Page *page : pages)
      appendRange(ranges, page->range);
    io.data_pages += pages.size();
    auto buf = gather(file, ranges, io, dictionary ? dict_buf : nullptr);
    const bool all_pages = (selected_rows == chunk.rows);
    auto emit_probe = [](Probe &probe, uint32_t row) {
      if (!probe.enabled)
        return;
      if (probe.direct_hits) {
        probe.direct_hits->emplace_back(probe.group, row);
        return;
      }
      if (probe.selection->all || probe.single_term) {
        probe.kept.push_back(row);
        return;
      }
      if (!probe.selection->ranges.empty()) {
        auto &rs = std::as_const(probe.selection->ranges);
        while (probe.range_cursor < rs.size() &&
               rs[probe.range_cursor].end <= row)
          ++probe.range_cursor;
        if (probe.range_cursor < rs.size() &&
            row >= rs[probe.range_cursor].first)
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
    };
    if (single_eq) {
      auto &probe = probes[0];
      const std::string_view target = key(*probe.term);
      const char *t_data = target.data();
      const size_t t_len = target.size();
      const bool dict_cache = chunk.dictionary_only;
      const char *hit_ptr = nullptr;
      if (all_pages && probe.direct_hits) {
        auto &out = *probe.direct_hits;
        const uint32_t g = probe.group;
        visitValues(buf, chunk, selected_rows,
                    [&](uint32_t row, std::string_view value) {
                      if ((dict_cache && value.data() == hit_ptr) ||
                          (value.size() == t_len &&
                           (t_len == 0 ||
                            std::memcmp(value.data(), t_data, t_len) == 0))) {
                        if (dict_cache)
                          hit_ptr = value.data();
                        out.emplace_back(g, row);
                      }
                    });
      } else {
        auto current = pages.begin();
        uint32_t end = (*current)->end - (*current)->first;
        visitValues(buf, chunk, selected_rows,
                    [&](uint32_t local, std::string_view value) {
                      if ((dict_cache && value.data() == hit_ptr) ||
                          (value.size() == t_len &&
                           (t_len == 0 ||
                            std::memcmp(value.data(), t_data, t_len) == 0))) {
                        if (dict_cache)
                          hit_ptr = value.data();
                        uint32_t row = local;
                        if (!all_pages) {
                          while (local >= end) {
                            ++current;
                            end += (*current)->end - (*current)->first;
                          }
                          row = (*current)->end - (end - local);
                        }
                        emit_probe(probe, row);
                      }
                    });
      }
    } else {
      auto current = pages.begin();
      uint32_t end = (*current)->end - (*current)->first;
      visitValues(buf, chunk, selected_rows,
                  [&](uint32_t local, std::string_view value) {
                    if (!all_pages) {
                      while (local >= end) {
                        ++current;
                        end += (*current)->end - (*current)->first;
                      }
                    }
                    uint32_t row =
                        all_pages ? local : ((*current)->end - (end - local));
                    dispatch(value,
                             [&](Probe &probe) { emit_probe(probe, row); });
                  });
    }
  }
  for (auto &probe : probes) {
    probe.selection->all = false;
    probe.selection->ranges.clear();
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
using Writer =
    std::unique_ptr<fidx_col_writer, decltype(&fidx_col_writer_close)>;

size_t buildSidecar(File &file, Chunks &chunks, const bw_workload &work,
                    const ColumnSet &selected, const Bytes &source,
                    const char *path, Metrics &io) {
  std::vector<Writer> writers;
  std::array<fidx_col_writer *, BW_COLS> columns{};
  std::vector<fidx_col_writer *> published;
  for (unsigned col = 0; col < work.columns; ++col) {
    if (!selected[col])
      continue;
    check(fidx_col_writer_open(&columns[col], bw_names[col], bw_pipes[col],
                               1729, work.groups, work.rows));
    writers.emplace_back(columns[col], fidx_col_writer_close);
    published.push_back(columns[col]);
  }
  std::vector<uint8_t> map(directoryEnd(work.groups, work.columns));
  std::memcpy(map.data(), "PMAP", 4);
  toLe(map.data() + 4, 1, 4);
  toLe(map.data() + 8, work.groups, 4);
  toLe(map.data() + 12, work.columns, 4);
  for (uint32_t g = 0; g < work.groups; ++g) {
    for (unsigned col = 0; col < work.columns; ++col) {
      if (!selected[col])
        continue;
      auto &chunk = chunks[g][col];
      auto *writer = columns[col];
      bool skip = chunk.rows < FIDX_MIN_ROWS;
      check(skip ? fidx_col_writer_skip(writer)
                 : fidx_col_writer_begin(writer));
      if (chunk.rows) {
        auto buf = read(file, chunk.range, io);
        visitColumn(
            std::make_unique<RecordingReader>(buf, chunk), chunk, chunk.rows,
            [&](uint32_t, std::string_view value) {
              if (!skip)
                check(fidx_col_writer_add(writer, value.data(), value.size()));
            });
      }
      if (!skip) {
        std::vector<uint32_t> page_ends;
        page_ends.reserve(chunk.data.size());
        for (const auto &page : chunk.data)
          page_ends.push_back(page.end);
        check(fidx_col_writer_set_pages(
            writer, page_ends.data(), static_cast<uint32_t>(page_ends.size())));
        check(fidx_col_writer_end(writer));
      }
      appendChunk(map, g, col, chunk);
      io.data_pages += chunk.data.size();
      chunk.data.clear();
    }
  }
  check(fidx_publish(path, source.data(), published.data(), published.size(),
                     map.data(), map.size()));
  return map.size();
}

Hits indexed(File &file, const Chunks &chunks, const bw_workload &work,
             const ColumnSet &used, const fidx_file *block, double &map_s,
             size_t &map_bytes, Metrics &io) {
  auto reader_start = Clock::now();
  std::vector<Reader> readers;
  for (unsigned col = 0; col < BW_COLS; ++col) {
    fidx_reader *raw = nullptr;
    if (used[col])
      check(fidx_column(block, bw_names[col], &raw));
    readers.emplace_back(raw, fidx_reader_close);
  }
  io.reader_open_s = seconds(reader_start);
  std::vector<std::vector<uint64_t>> batch_masks(work.query_count);
  {
    auto probe_start = Clock::now();
    for (uint32_t q = 0; q < work.query_count; ++q) {
      auto &query = std::as_const(work.queries[q]);
      if (query.count != 1)
        continue;
      auto &term = query.terms[0];
      fidx_reader *reader = readers[term.column].get();
      if (!reader)
        continue;
      fidx_prepared_key prepared{};
      check(fidx_key_prepare(reader, static_cast<fidx_predicate>(term.predicate),
                             term.key, term.size, &prepared));
      batch_masks[q].resize(work.groups);
      check(fidx_probe_groups(reader, &prepared, 0, work.groups,
                              batch_masks[q].data()));
    }
    io.lookup_s += seconds(probe_start);
  }
  std::optional<PageMap> lazy_map;
  auto ensureMap = [&]() -> const PageMap & {
    if (!lazy_map) {
      auto map_start = Clock::now();
      lazy_map.emplace(block, work.groups, work.columns);
      map_s += seconds(map_start);
      map_bytes = lazy_map->size();
    }
    return *lazy_map;
  };
  Hits hits(work.query_count);
  for (uint32_t g = 0; g < work.groups; ++g) {
    std::vector<Selection> candidates(work.query_count);
    bool any_active = false;
    for (uint32_t q = 0; q < work.query_count; ++q) {
      uint64_t mask = 0;
      fidx_status status = FIDX_UNAVAILABLE;
      if (!batch_masks[q].empty()) {
        mask = batch_masks[q][g];
        status = (mask == FIDX_ALL_BLOCKS) ? FIDX_UNAVAILABLE : FIDX_OK;
      } else {
        auto &query = std::as_const(work.queries[q]);
        fidx_term terms[BW_COLS];
        for (unsigned t = 0; t < query.count; ++t) {
          auto &term = query.terms[t];
          terms[t] = {readers[term.column].get(),
                      static_cast<fidx_predicate>(term.predicate), term.key,
                      term.size};
        }
        auto probe_start = Clock::now();
        status = query.count == 1
                     ? fidx_lookup_blocks(terms[0].index, g, work.rows[g],
                                          terms[0].predicate, terms[0].key,
                                          terms[0].key_size, &mask)
                     : fidx_and_blocks(g, work.rows[g], terms, query.count,
                                       &mask);
        io.lookup_s += seconds(probe_start);
      }
      if (status == FIDX_OK) {
        ++io.index_groups;
        if (mask == 0) {
          ++io.empty_selections;
        } else {
          struct RangeCollector {
            std::vector<RowRange> *ranges;
            uint64_t count;
          } collector{&candidates[q].ranges, 0};
          auto emit_fn = [](void *ctx, uint32_t start_row,
                            uint32_t end_row) -> bool {
            auto *c = static_cast<RangeCollector *>(ctx);
            c->ranges->push_back({start_row, end_row});
            c->count += end_row - start_row;
            return true;
          };
          const fidx_reader *emit_reader =
              work.queries[q].count == 1
                  ? readers[work.queries[q].terms[0].column].get()
                  : nullptr;
          fidx_emit_ranges(emit_reader, g, work.rows[g], mask, emit_fn,
                           &collector);
          io.candidates += collector.count;
          any_active = true;
        }
      } else {
        require(status == FIDX_UNAVAILABLE, fidx_status_string(status));
        ++io.fallback_groups;
        candidates[q].all = work.rows[g] != 0;
        any_active |= candidates[q].all;
      }
    }
    if (!any_active)
      continue;
    const PageMap &map = ensureMap();
    std::array<unsigned, BW_COLS> order{};
    std::iota(order.begin(), order.end(), 0u);
    std::stable_partition(order.begin(), order.end(), [&](unsigned col) {
      return used[col] && map.dictionaryOnly(g, col);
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
            probes.push_back({&term, &selection, selection.rows.cbegin(), 0, {},
                              true, query.count == 1 ? &hits[q] : nullptr, g,
                              query.count == 1});
        }
      }
      if (!probes.empty()) {
        auto map_start = Clock::now();
        auto chunk = map.load(g, col, chunks[g][col]);
        io.map_decode_s += seconds(map_start);
        auto parquet_start = Clock::now();
        refine(file, chunk, probes, io);
        io.parquet_s += seconds(parquet_start);
      }
    }
    for (uint32_t q = 0; q < work.query_count; ++q) {
      if (!candidates[q].rows.empty()) {
        hits[q].reserve(hits[q].size() + candidates[q].rows.size());
        for (auto row : candidates[q].rows)
          hits[q].emplace_back(g, row);
      }
    }
  }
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
      io.decoded_rows += chunks[g][col].rows;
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
  require((argc == 6 || argc == 8) && std::string_view(argv[4]) == "--sidecar",
          "usage: fidx-parquet-replay build|both|scan|indexed PARQUET "
          "WORKLOAD_DIR --sidecar FILE.fidx [--query ORDINAL]");
  const std::string_view kMode = argv[1];
  require(kMode == "build" || kMode == "both" || kMode == "scan" ||
              kMode == "indexed",
          "invalid replay mode");
  const char *parquet_path = argv[2], *sidecar_path = argv[5];
  const std::string kWorkloadDir = argv[3];
  Workload work(kWorkloadDir + "/workload.bin");
  std::optional<uint32_t> selected;
  if (argc == 8) {
    require(kMode != "build" && std::string_view(argv[6]) == "--query",
            "--query is only available for replay");
    const std::string_view kOrdinal = argv[7];
    const char *end = kOrdinal.data() + kOrdinal.size();
    uint32_t ordinal = 0;
    const auto kParsed = std::from_chars(kOrdinal.data(), end, ordinal);
    require(kParsed.ec == std::errc{} && kParsed.ptr == end &&
                ordinal < work.query_count,
            "invalid query ordinal");
    selected = ordinal;
  }
  if (kMode == "build") {
    const std::string_view kSidecar(sidecar_path);
    struct stat parquet_stat {
    }, sidecar_stat{};
    require(kSidecar.size() > 5 &&
                kSidecar.substr(kSidecar.size() - 5) == ".fidx" &&
                !stat(parquet_path, &parquet_stat) &&
                (stat(sidecar_path, &sidecar_stat) ||
                 parquet_stat.st_dev != sidecar_stat.st_dev ||
                 parquet_stat.st_ino != sidecar_stat.st_ino),
            "sidecar must be a separate .fidx file");
    auto start = Clock::now();
    auto file = unwrap(File::Open(parquet_path));
    int64_t size = unwrap(file->GetSize());
    auto footer = readFooter(*file, size);
    auto source = footer.identity(size);
    ColumnSet all{};
#ifdef FIDX_ID_COLUMNS_ONLY
    // Keep logical schema ordinals in PMAP; publish only the two ID members.
    all[4] = all[5] = true;
#else
    std::fill_n(all.begin(), work.columns, true);
#endif
    auto metadata = footer.metadata();
    auto chunks = chunksFor(*metadata, footer.start, work, all);
    Metrics io;
    size_t map_bytes =
        buildSidecar(*file, chunks, work, all, source, sidecar_path, io);
    double elapsed = seconds(start);
    check(fidx_verify_file(sidecar_path));
    fidx_file *raw = nullptr;
    check(fidx_open(&raw, sidecar_path, source.data(), FIDX_OPEN_FAST));
    Block block(raw, fidx_close);
    const auto kColumns = std::count(all.begin(), all.end(), true);
    require(fidx_column_count(block.get()) == kColumns,
            "published column count differs from selected columns");
    require(!stat(sidecar_path, &sidecar_stat),
            "cannot stat published sidecar");
    std::cout << "{\"phase\":\"build\",\"elapsed_s\":" << elapsed
              << ",\"file_bytes\":" << size
              << ",\"footer_bytes\":" << footer.bytes
              << ",\"parquet_bytes\":" << io.bytes
              << ",\"ranges\":" << io.ranges << ",\"groups\":" << work.groups
              << ",\"columns\":" << kColumns << ",\"map_bytes\":" << map_bytes
              << ",\"data_pages\":" << io.data_pages
              << ",\"sidecar_file_bytes\":" << sidecar_stat.st_size << "}\n";
    return 0;
  }
  auto oracle = readOracle(kWorkloadDir + "/oracle.rows", work);
  bw_workload replay = work;
  const auto kFirstQuery = selected.value_or(0);
  if (selected) {
    replay.query_count = 1;
    replay.queries += *selected;
    auto exact = std::move(oracle[*selected]);
    oracle.clear();
    oracle.push_back(std::move(exact));
  }
  ColumnSet used{};
  for (uint32_t q = 0; q < replay.query_count; ++q)
    for (uint32_t t = 0; t < replay.queries[q].count; ++t)
      used[replay.queries[q].terms[t].column] = true;
  auto digest = resultDigest(oracle, kFirstQuery);
  size_t matches_count = 0;
  for (const auto &rows : oracle)
    matches_count += rows.size();
  for (bool use_index : {false, true}) {
    if (kMode == (use_index ? "scan" : "indexed"))
      continue;
    for (bool cold : {true, false}) {
      if (cold) {
        require(bw_evict(parquet_path) != 0, "Parquet eviction advice failed");
        if (use_index)
          require(bw_evict(sidecar_path) != 0,
                  "sidecar eviction advice failed");
      }
      Metrics io;
      auto disk = storageBytes();
      auto start = Clock::now();
      auto file = unwrap(File::Open(parquet_path));
      int64_t size = unwrap(file->GetSize());
      double parquet_open_s = seconds(start);
      auto identity_start = Clock::now();
      auto footer = readFooter(*file, size);
      auto source = use_index ? footer.identity(size) : Bytes{};
      double identity_s = seconds(identity_start);
      auto metadata_start = Clock::now();
      auto metadata = footer.metadata();
      auto chunks = chunksFor(*metadata, footer.start, replay, used);
      double metadata_s = seconds(metadata_start);
      double open_s = 0, map_s = 0;
      size_t map_bytes = 0;
      Hits hits;
      if (use_index) {
        auto open_start = Clock::now();
        fidx_file *raw = nullptr;
        check(fidx_open(&raw, sidecar_path, source.data(), FIDX_OPEN_FAST));
        Block block(raw, fidx_close);
        open_s = seconds(open_start);
        hits = indexed(*file, chunks, replay, used, block.get(), map_s,
                       map_bytes, io);
      } else {
        auto parquet_start = Clock::now();
        hits = fullScan(*file, chunks, replay, io);
        io.parquet_s = seconds(parquet_start);
      }
      double elapsed = seconds(start);
      auto kernel = readDelta(disk, storageBytes());
      auto actual = resultDigest(hits, kFirstQuery);
      require(hits == oracle && actual == digest,
              "result_digest disagrees with full-scan oracle");
      std::cout << "{\"phase\":\"" << (use_index ? "indexed" : "full_scan")
                << "\",\"cache\":\"" << (cold ? "cold" : "warm")
                << "\",\"elapsed_s\":" << elapsed << ",\"query\":"
                << (selected ? std::to_string(*selected) : "null")
                << ",\"queries\":" << replay.query_count
                << ",\"parquet_open_s\":" << parquet_open_s
                << ",\"footer_s\":" << identity_s
                << ",\"footer_bytes\":" << footer.bytes
                << ",\"footer_ranges\":" << footer.reads
                << ",\"sidecar_open_s\":" << open_s
                << ",\"reader_open_s\":" << io.reader_open_s
                << ",\"metadata_s\":" << metadata_s << ",\"map_s\":" << map_s
                << ",\"map_bytes\":" << map_bytes
                << ",\"map_decode_s\":" << io.map_decode_s
                << ",\"lookup_s\":" << io.lookup_s
                << ",\"parquet_s\":" << io.parquet_s
                << ",\"parquet_bytes\":" << io.bytes
                << ",\"kernel_bytes\":" << kernel << ",\"ranges\":" << io.ranges
                << ",\"data_pages\":" << io.data_pages
                << ",\"dictionary_reads\":" << io.dictionary_reads
                << ",\"dictionary_rejects\":" << io.dictionary_rejects
                << ",\"sidecar_bytes\":null"
                << ",\"indexed_groups\":" << io.index_groups
                << ",\"fallback_groups\":" << io.fallback_groups
                << ",\"candidates\":" << io.candidates
                << ",\"empty_selections\":" << io.empty_selections
                << ",\"decoded_rows\":" << io.decoded_rows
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
