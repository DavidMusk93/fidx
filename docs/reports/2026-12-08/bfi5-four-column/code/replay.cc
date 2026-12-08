// Same original-byte Parquet decoder and exact row recheck for both indexes.
#define main fidx_replay_main
#define FIDX_TIDE_ARROW8
#include "parquet_support.h"
#undef main

#include <fringedb/detail/block_filter_index.h>
#include <fringedb/v2/storage/bfi5_writer.h>
#include <set>

namespace {
namespace bfi = fringedb::detail::bfi5;
namespace writer = fringedb::v2::storage;
using TideIndex = fringedb::detail::BlockFilterIndex;
using Stats = fringedb::detail::Bfi5ReadStats;

void checkTide(const fringedb::Status &status) {
  if (!status.ok())
    throw std::runtime_error(status.ToString());
}

uint64_t fingerprint(const parquet::FileMetaData &metadata) {
  // The sparse corpus is a flat binary/string schema.
  std::vector<bfi::SchemaElement> schema;
  bfi::SchemaElement root;
  root.name = metadata.schema()->schema_root()->name();
  root.children = metadata.num_columns();
  schema.push_back(root);
  for (int i = 0; i < metadata.num_columns(); ++i) {
    const auto *column = metadata.schema()->Column(i);
    require(column->physical_type() == parquet::Type::BYTE_ARRAY &&
                column->max_repetition_level() == 0 &&
                column->max_definition_level() <= 1 &&
                (column->converted_type() == parquet::ConvertedType::NONE ||
                 column->converted_type() == parquet::ConvertedType::UTF8),
            "BFI5 benchmark requires flat binary/string columns");
    bfi::SchemaElement element;
    element.name = column->name();
    element.repetition = column->max_definition_level() ? 1 : 0;
    element.physical = 6; // Parquet BYTE_ARRAY.
    element.logical =
        column->converted_type() == parquet::ConvertedType::UTF8 ? 1 : 0;
    schema.push_back(element);
  }
  auto result = bfi::SchemaFingerprint(schema);
  require(result.has_value(), "schema fingerprint rejected");
  return *result;
}

void buildBfi(const char *parquet_path, const char *sidecar_path,
              const bw_workload &work) {
  struct stat source {
  }, target{};
  const std::string_view path(sidecar_path);
  require(path.size() > 4 && path.substr(path.size() - 4) == ".bfi" &&
              !stat(parquet_path, &source) &&
              (stat(sidecar_path, &target) || source.st_dev != target.st_dev ||
               source.st_ino != target.st_ino),
          "BFI output must be a separate .bfi file");
  const auto kStart = Clock::now();
  auto file = unwrap(File::Open(parquet_path));
  auto footer = readFooter(*file, unwrap(file->GetSize()));
  auto metadata = footer.metadata();
  ColumnSet all{};
  all.fill(true);
  auto chunks = chunksFor(*metadata, footer.start, work, all);
  Metrics io;
  std::vector<std::pair<unsigned, unsigned>> adaptive_groups;
  {
    writer::Bfi5FileOptions options;
    options.version = 2;
    options.schema_fingerprint = fingerprint(*metadata);
    options.parquet_rg_count = options.covered_rg_count = work.groups;
    for (unsigned col = 0; col < BW_COLS; ++col) {
      writer::Bfi5Column column;
      column.ordinal = chunks[0][col].ordinal;
      column.name = bw_names[col];
      writer::Bfi5HllSketch block_sketch;
      for (uint32_t g = 0; g < work.groups; ++g) {
        const auto &kChunk = chunks[g][col];
        const auto kDecodeStart = Clock::now();
        auto buffer = read(*file, kChunk.range, io);
        std::vector<std::optional<std::string>> values;
        values.reserve(kChunk.rows);
        auto input = std::make_shared<arrow::io::BufferReader>(buffer);
        visitColumn(pager(input, kChunk, kChunk.rows), kChunk, kChunk.rows,
                    [&](uint32_t, std::string_view value) {
                      if (value.data())
                        values.emplace_back(std::string(value));
                      else
                        values.emplace_back(std::nullopt);
                    });
        io.decode_materialize_s += seconds(kDecodeStart);
        const auto kEncodeStart = Clock::now();
        writer::Bfi5HllSketch sketch;
        std::set<std::string> exact;
        uint64_t exact_bytes = 0;
        bool abandoned = false;
        // Mirrors deployed BuildBlockFilterIndex's 4096-value / 1 MiB gate.
        auto observe = [&](std::string_view value) {
          sketch.Insert(value);
          if (abandoned)
            return;
          if (value.size() > (1ULL << 20) - exact_bytes) {
            abandoned = true;
            exact.clear();
            return;
          }
          auto inserted = exact.emplace(value);
          if (inserted.second)
            exact_bytes += inserted.first->size();
          if (exact.size() > 4096 || exact_bytes > (1ULL << 20)) {
            abandoned = true;
            exact.clear();
          }
        };
        for (const auto &value : values)
          if (value)
            observe(*value);
        writer::Bfi5RgPayload payload;
        if (!abandoned) {
          payload.exact = writer::EncodeBfi5ExactPayload(
              std::vector<std::string>(exact.begin(), exact.end()));
          payload.ndv = exact.size();
          payload.encoding = 1;
        } else {
          const auto kNdv = static_cast<uint32_t>(std::min<uint64_t>(
              std::max<uint64_t>(sketch.ConservativeEstimate(), 4097),
              UINT32_MAX));
          writer::Bfi5SbbfBuilder detail(9,
                                         writer::Bfi5SbbfBlocksForNdv(kNdv, 9));
          // Revisit materialized strings, matching the deployed vector path.
          for (const auto &value : values)
            if (value)
              detail.Insert(*value);
          payload.sbbf_detail = detail.Finish();
          payload.ndv = UINT32_MAX;
          payload.encoding = 2;
        }
        block_sketch.Merge(sketch);
        adaptive_groups.emplace_back(col, payload.encoding);
        column.row_groups.push_back(std::move(payload));
        io.encode_s += seconds(kEncodeStart);
      }
      options.sketches[column.ordinal] = std::move(block_sketch);
      options.columns.push_back(std::move(column));
    }
    // Four-column forced-coverage benchmark: auto-disable and the table-wide
    // 1% policy are intentionally absent; their effect is reported separately.
    checkTide(writer::WriteBfi5File(sidecar_path, options));
  }
  const double kElapsed = seconds(kStart);
  std::shared_ptr<TideIndex> reopened;
  Stats stats;
  checkTide(TideIndex::ReadForPruning(sidecar_path, reopened, stats));
  require(reopened && reopened->is_bfi5() &&
              reopened->bfi5_header().version == 2 &&
              reopened->bfi5_header().columns.size() == BW_COLS &&
              reopened->bfi5_header().covered_rg_count == work.groups,
          "BFI5 v2 header or four-column coverage mismatch");
  std::cout << "{\"phase\":\"build\",\"format\":\"BFI5\",\"version\":2"
            << ",\"elapsed_s\":" << kElapsed
            << ",\"columns\":4,\"groups\":" << work.groups
            << ",\"parquet_bytes\":" << io.bytes
            << ",\"decode_materialize_s\":" << io.decode_materialize_s
            << ",\"encode_s\":" << io.encode_s << ",\"ranges\":" << io.ranges
            << ",\"sidecar_file_bytes\":" << reopened->bfi5_header().file_bytes
            << ",\"structures\":[";
  bool first = true;
  for (const auto &column : reopened->bfi5_header().columns) {
    require(column.structure != bfi::Structure::kNotBuilt,
            "four-column BFI has a NOT_BUILT column");
    if (!first)
      std::cout << ',';
    first = false;
    std::cout << "{\"ordinal\":" << column.original_column
              << ",\"structure\":" << static_cast<unsigned>(column.structure)
              << ",\"summary_bytes\":" << column.summary_bytes
              << ",\"detail_bytes\":" << column.detail_bytes << '}';
  }
  std::cout << "],\"adaptive_groups\":[";
  first = true;
  std::array<unsigned, BW_COLS> group_ordinals{};
  for (const auto &entry : adaptive_groups) {
    if (!first)
      std::cout << ',';
    first = false;
    std::cout << "{\"column\":" << entry.first
              << ",\"group\":" << group_ordinals[entry.first]++
              << ",\"encoding\":" << entry.second << '}';
  }
  std::cout << "]}\n";
}

Hits bfiScan(File &file, const Chunks &chunks, const bw_workload &work,
             const TideIndex &index, uint64_t schema, Metrics &io,
             Stats &stats) {
  using Slot = std::pair<uint32_t, uint32_t>;
  std::array<std::unordered_map<std::string_view, std::vector<Slot>>, BW_COLS>
      selected;
  for (uint32_t q = 0; q < work.query_count; ++q) {
    const auto &kTerm = work.queries[q].terms[0];
    require(work.queries[q].count == 1 && kTerm.predicate == FIDX_EQ,
            "comparison requires one full-value equality predicate");
    const auto kStart = Clock::now();
    auto result =
        index.ProbeBfi5(chunks[0][kTerm.column].ordinal, bw_names[kTerm.column],
                        schema, work.groups, {std::string(key(kTerm))}, stats);
    io.lookup_s += seconds(kStart);
    require(!result || result->row_groups.size() == work.groups,
            "BFI5 candidate bitmap length mismatch");
    for (uint32_t g = 0; g < work.groups; ++g) {
      if (result)
        ++io.index_groups;
      else
        ++io.fallback_groups;
      if (!result || result->row_groups[g]) {
        io.candidates += work.rows[g];
        selected[kTerm.column][key(kTerm)].emplace_back(q, g);
      } else {
        ++io.empty_selections;
      }
    }
  }
  Hits hits(work.query_count);
  const auto kStart = Clock::now();
  for (uint32_t g = 0; g < work.groups; ++g) {
    for (unsigned col = 0; col < BW_COLS; ++col) {
      std::unordered_map<std::string_view, std::vector<uint32_t>> exact;
      for (const auto &item : selected[col])
        for (auto slot : item.second)
          if (slot.second == g)
            exact[item.first].push_back(slot.first);
      if (exact.empty() || !chunks[g][col].rows)
        continue;
      const auto &kChunk = chunks[g][col];
      io.decoded_rows += kChunk.rows;
      visitValues(read(file, kChunk.range, io), kChunk, kChunk.rows,
                  [&](uint32_t row, std::string_view value) {
                    auto found = exact.find(value);
                    if (found != exact.end())
                      for (auto q : found->second)
                        hits[q].emplace_back(g, row);
                  });
    }
  }
  io.parquet_s = seconds(kStart);
  return hits;
}
} // namespace

int main(int argc, char **argv) try {
  if (argc >= 2 && std::string_view(argv[1]) != "bfi" &&
      std::string_view(argv[1]) != "build-bfi")
    return fidx_replay_main(argc, argv);
  require((argc == 6 || argc == 8) && std::string_view(argv[4]) == "--sidecar",
          "usage: replay build-bfi|bfi PARQUET WORKLOAD --sidecar FILE.bfi "
          "[--query ORDINAL]");
  Workload work(std::string(argv[3]) + "/workload.bin");
  if (std::string_view(argv[1]) == "build-bfi") {
    require(argc == 6, "generation does not accept a query ordinal");
    buildBfi(argv[2], argv[5], work);
    return 0;
  }
  auto oracle = readOracle(std::string(argv[3]) + "/oracle.rows", work);
  bw_workload replay = work;
  uint32_t first = 0;
  if (argc == 8) {
    require(std::string_view(argv[6]) == "--query", "expected --query");
    const std::string_view text(argv[7]);
    const auto kParsed =
        std::from_chars(text.data(), text.data() + text.size(), first);
    require(kParsed.ec == std::errc{} &&
                kParsed.ptr == text.data() + text.size() &&
                first < work.query_count,
            "invalid query ordinal");
    replay.query_count = 1;
    replay.queries += first;
    auto rows = std::move(oracle[first]);
    oracle.clear();
    oracle.push_back(std::move(rows));
  }
  ColumnSet used{};
  for (uint32_t q = 0; q < replay.query_count; ++q)
    used[replay.queries[q].terms[0].column] = true;
  for (bool cold : {true, false}) {
    if (cold)
      require(evictFile(argv[2]) && evictFile(argv[5]),
              "eviction advice failed");
    Metrics io;
    Stats stats;
    const auto kDisk = storageBytes();
    const auto kStart = Clock::now();
    auto file = unwrap(File::Open(argv[2]));
    auto footer = readFooter(*file, unwrap(file->GetSize()));
    auto metadata = footer.metadata();
    auto chunks = chunksFor(*metadata, footer.start, replay, used);
    std::shared_ptr<TideIndex> index;
    checkTide(TideIndex::ReadForPruning(argv[5], index, stats));
    require(index && index->is_bfi5(), "expected actual BFI5 file");
    auto hits = bfiScan(*file, chunks, replay, *index, fingerprint(*metadata),
                        io, stats);
    index.reset();
    const double kElapsed = seconds(kStart);
    require(hits == oracle, "BFI5 exact rows disagree with independent oracle");
    const auto kDigest = resultDigest(hits, first);
    std::cout << "{\"phase\":\"indexed\",\"format\":\"BFI5\",\"cache\":\""
              << (cold ? "cold" : "warm") << "\",\"elapsed_s\":" << kElapsed
              << ",\"query\":" << (argc == 8 ? std::to_string(first) : "null")
              << ",\"queries\":" << replay.query_count
              << ",\"footer_bytes\":" << footer.bytes
              << ",\"lookup_s\":" << io.lookup_s
              << ",\"parquet_s\":" << io.parquet_s
              << ",\"parquet_bytes\":" << io.bytes
              << ",\"kernel_bytes\":" << readDelta(kDisk, storageBytes())
              << ",\"ranges\":" << io.ranges
              << ",\"indexed_groups\":" << io.index_groups
              << ",\"fallback_groups\":" << io.fallback_groups
              << ",\"candidates\":" << io.candidates
              << ",\"decoded_rows\":" << io.decoded_rows
              << ",\"result_digest\":\"" << kDigest << "\",\"read_stats\":{";
    bool first_stat = true;
    stats.Visit([&](const char *name, uint64_t amount) {
      if (!first_stat)
        std::cout << ',';
      first_stat = false;
      std::cout << '"' << name << "\":" << amount;
    });
    std::cout << "}}\n" << std::flush;
  }
  return 0;
} catch (const std::exception &error) {
  std::cerr << "four-column-replay: " << error.what() << '\n';
  return 1;
}
