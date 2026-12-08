// The candidate-row-group adapter deliberately reuses the native full scan.
// Tide chooses groups; the same Parquet decoder verifies original ID equality.
#define main fidx_replay_main
#define FIDX_TIDE_ARROW8
#define FIDX_ID_COLUMNS_ONLY
#include "parquet_replay.cc"
#undef main

#include <fringedb/detail/block_filter_index.h>

namespace {
using TideIndex = fringedb::detail::BlockFilterIndex;

void checkTide(const fringedb::Status &status) {
  if (!status.ok())
    throw std::runtime_error(status.ToString());
}

void requireIds(const bw_workload &work) {
  require(work.columns == BW_COLS, "BFI replay requires the six-column schema");
  for (uint32_t q = 0; q < work.query_count; ++q) {
    const auto &kQuery = work.queries[q];
    require(kQuery.count == 1 && kQuery.terms[0].predicate == FIDX_EQ &&
                kQuery.terms[0].column >= 4 && kQuery.terms[0].column <= 5,
            "BFI replay requires independent full-ID equality queries");
  }
}

void requireSeparate(const char *source, const char *sidecar) {
  const std::string_view name(sidecar);
  struct stat original {
  }, target{};
  require(name.size() > 4 && name.substr(name.size() - 4) == ".bfi" &&
              !stat(source, &original) &&
              (stat(sidecar, &target) || original.st_dev != target.st_dev ||
               original.st_ino != target.st_ino),
          "BFI sidecar must be a separate .bfi file");
}

void buildBfi(const char *parquet_path, const char *sidecar_path,
              const bw_workload &work) {
  requireSeparate(parquet_path, sidecar_path);
  const auto kStart = Clock::now();
  auto file = unwrap(File::Open(parquet_path));
  const auto kSize = unwrap(file->GetSize());
  auto footer = readFooter(*file, kSize);
  auto metadata = footer.metadata();
  ColumnSet ids{};
  ids[4] = ids[5] = true;
  auto chunks = chunksFor(*metadata, footer.start, work, ids);
  TideIndex index;
  index.ConfigureHeader(0, 0, metadata->num_columns(),
                        {chunks[0][4].ordinal, chunks[0][5].ordinal});
  // BFI3's merged format uses a common bucket count across row groups.
  const auto kBuckets = TideIndex::AutoHashBucketCount(
      *std::max_element(work.rows, work.rows + work.groups));
  Metrics io;
  for (uint32_t g = 0; g < work.groups; ++g) {
    index.StartNewRowGroup();
    for (unsigned col : {4u, 5u}) {
      auto &chunk = chunks[g][col];
      index.UpdateHashSummaryForEach(
          chunk.ordinal, kBuckets, 1, [&](auto emit) {
            if (chunk.rows)
              visitValues(read(*file, chunk.range, io), chunk, chunk.rows,
                          [&](uint32_t, std::string_view value) {
                            emit(value.data(), value.size());
                          });
          });
    }
  }
  checkTide(index.WriteMerged(sidecar_path));
  const double kElapsed = seconds(kStart);
  std::shared_ptr<TideIndex> reopened;
  checkTide(TideIndex::Read(sidecar_path, reopened));
  require(reopened && reopened->CoversAllRowGroups(work.groups),
          "BFI does not cover all source row groups");
  std::ifstream binary(sidecar_path, std::ios::binary);
  char magic[4]{};
  binary.read(magic, sizeof(magic));
  require(std::string_view(magic, 4) == "BFI3", "expected actual Tide BFI3");
  struct stat output {};
  require(!stat(sidecar_path, &output), "cannot stat built BFI");
  std::cout << "{\"phase\":\"build\",\"format\":\"BFI3\",\"elapsed_s\":"
            << kElapsed << ",\"groups\":" << work.groups
            << ",\"columns\":2,\"bucket_count\":" << kBuckets
            << ",\"hashes\":1,\"parquet_bytes\":" << io.bytes
            << ",\"ranges\":" << io.ranges
            << ",\"sidecar_file_bytes\":" << output.st_size << "}\n";
}

Hits bfiScan(File &file, const Chunks &chunks, const bw_workload &work,
             const TideIndex &index, Metrics &io) {
  using Slot = std::pair<uint32_t, uint32_t>;
  std::array<std::unordered_map<std::string_view, std::vector<Slot>>, BW_COLS>
      selected;
  for (uint32_t q = 0; q < work.query_count; ++q) {
    const auto &kTerm = work.queries[q].terms[0];
    const auto kStart = Clock::now();
    auto groups = index.CandidateRowGroupsByHashSummary(
        std::string(key(kTerm)), chunks[0][kTerm.column].ordinal);
    io.lookup_s += seconds(kStart);
    require(!groups || groups->size() == work.groups,
            "BFI candidate bitmap length mismatch");
    for (uint32_t g = 0; g < work.groups; ++g) {
      if (groups)
        ++io.index_groups;
      else
        ++io.fallback_groups;
      if (!groups || (*groups)[g]) {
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
    for (unsigned col : {4u, 5u}) {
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
  require(
      (argc == 6 || argc == 8) && std::string_view(argv[4]) == "--sidecar",
      "usage: bfi-replay build-bfi|bfi PARQUET WORKLOAD_DIR --sidecar FILE.bfi "
      "[--query ORDINAL]");
  Workload work(std::string(argv[3]) + "/workload.bin");
  requireIds(work);
  if (std::string_view(argv[1]) == "build-bfi") {
    require(argc == 6, "build-bfi does not accept --query");
    buildBfi(argv[2], argv[5], work);
    return 0;
  }
  auto oracle = readOracle(std::string(argv[3]) + "/oracle.rows", work);
  bw_workload replay = work;
  uint32_t first = 0;
  if (argc == 8) {
    require(std::string_view(argv[6]) == "--query", "expected --query");
    const std::string_view text(argv[7]);
    const auto kResult =
        std::from_chars(text.data(), text.data() + text.size(), first);
    require(kResult.ec == std::errc{} &&
                kResult.ptr == text.data() + text.size() &&
                first < work.query_count,
            "invalid BFI query ordinal");
    replay.query_count = 1;
    replay.queries += first;
    auto single = std::move(oracle[first]);
    oracle.clear();
    oracle.push_back(std::move(single));
  }
  ColumnSet used{};
  for (uint32_t q = 0; q < replay.query_count; ++q)
    used[replay.queries[q].terms[0].column] = true;
  size_t match_count = 0;
  for (const auto &rows : oracle)
    match_count += rows.size();
  const auto kExpected = resultDigest(oracle, first);
  for (bool cold : {true, false}) {
    if (cold)
      require(bw_evict(argv[2]) && bw_evict(argv[5]),
              "BFI/Parquet eviction advice failed");
    Metrics io;
    const auto kDisk = storageBytes();
    const auto kStart = Clock::now();
    auto file = unwrap(File::Open(argv[2]));
    const auto kSize = unwrap(file->GetSize());
    auto footer = readFooter(*file, kSize);
    auto metadata = footer.metadata();
    auto chunks = chunksFor(*metadata, footer.start, replay, used);
    const auto kOpenStart = Clock::now();
    std::shared_ptr<TideIndex> index;
    checkTide(TideIndex::Read(argv[5], index));
    require(index && index->CoversAllRowGroups(work.groups),
            "BFI sidecar coverage mismatch");
    const double kOpenSeconds = seconds(kOpenStart);
    auto hits = bfiScan(*file, chunks, replay, *index, io);
    const double kElapsed = seconds(kStart);
    auto actual = resultDigest(hits, first);
    require(hits == oracle && actual == kExpected,
            "BFI result rows/digest disagree with the full-scan oracle");
    std::cout << "{\"phase\":\"indexed\",\"format\":\"BFI3\",\"cache\":\""
              << (cold ? "cold" : "warm") << "\",\"elapsed_s\":" << kElapsed
              << ",\"query\":" << (argc == 8 ? std::to_string(first) : "null")
              << ",\"queries\":" << replay.query_count
              << ",\"footer_bytes\":" << footer.bytes
              << ",\"footer_ranges\":" << footer.reads
              << ",\"sidecar_open_s\":" << kOpenSeconds
              << ",\"sidecar_bytes\":" << index->read_stats().index_read_bytes
              << ",\"sidecar_ranges\":" << index->read_stats().index_read_ops
              << ",\"lookup_s\":" << io.lookup_s
              << ",\"parquet_s\":" << io.parquet_s
              << ",\"parquet_bytes\":" << io.bytes
              << ",\"kernel_bytes\":" << readDelta(kDisk, storageBytes())
              << ",\"ranges\":" << io.ranges
              << ",\"indexed_groups\":" << io.index_groups
              << ",\"fallback_groups\":" << io.fallback_groups
              << ",\"candidates\":" << io.candidates
              << ",\"empty_selections\":" << io.empty_selections
              << ",\"decoded_rows\":" << io.decoded_rows
              << ",\"matches\":" << match_count << ",\"result_digest\":\""
              << actual << "\"}\n"
              << std::flush;
  }
  return 0;
} catch (const std::exception &error) {
  std::cerr << "bfi-replay: " << error.what() << '\n';
  return 1;
}
