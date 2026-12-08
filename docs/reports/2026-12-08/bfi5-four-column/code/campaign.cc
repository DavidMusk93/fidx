// Bounded, hermetic orchestration. Authoring Python never dispatches
// benchmarks.
#include "workload.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sched.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
constexpr size_t kOutputBound = 8U << 20;
constexpr char kVerification[] =
    "{\"schema\":1,\"datasets\":5,\"cpu\":8,"
    "\"real_generation_trials\":3,\"real_filter_trials\":3,"
    "\"exact_rows_verified\":true}\n";

struct RunResult {
  std::string output;
  int exit_code = -1;
  int signal = 0;
  const char *error = nullptr;
};

RunResult run(const std::filesystem::path &replay,
              const std::vector<std::string> &arguments) {
  std::vector<std::string> command{
      "/work/bundle-current/lib/ld-linux-x86-64.so.2", "--library-path",
      "/work/bundle-current/lib", replay.string()};
  command.insert(command.end(), arguments.begin(), arguments.end());
  std::vector<char *> pointers;
  for (auto &arg : command)
    pointers.push_back(arg.data());
  pointers.push_back(nullptr);
  RunResult result;
  // Allocate before fork; no growing buffer can unwind past an owned child.
  result.output.reserve(kOutputBound);
  int fds[2];
  if (pipe(fds)) {
    result.error = "pipe failed";
    return result;
  }
  const auto kPid = fork();
  if (kPid < 0) {
    close(fds[0]);
    close(fds[1]);
    result.error = "fork failed";
    return result;
  }
  if (!kPid) {
    close(fds[0]);
    if (dup2(fds[1], STDOUT_FILENO) < 0)
      _exit(126);
    if (fds[1] != STDOUT_FILENO)
      close(fds[1]);
    execv(command.front().c_str(), pointers.data());
    _exit(127);
  }
  close(fds[1]);
  std::array<char, 8192> buffer{};
  for (;;) {
    const auto kCount = read(fds[0], buffer.data(), buffer.size());
    if (kCount < 0 && errno == EINTR)
      continue;
    if (kCount < 0) {
      result.error = "stdout read failed";
      kill(kPid, SIGKILL);
      break;
    }
    if (!kCount)
      break;
    const auto kKept = std::min(static_cast<size_t>(kCount),
                                kOutputBound - result.output.size());
    result.output.append(buffer.data(), kKept);
    // Drain excess output without retaining it; CF owns the campaign deadline.
    if (kKept != static_cast<size_t>(kCount))
      result.error = "stdout exceeded bound";
  }
  if (close(fds[0]) && !result.error)
    result.error = "stdout close failed";
  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(kPid, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != kPid) {
    result.error = "waitpid failed";
  } else if (WIFEXITED(status)) {
    result.exit_code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    result.signal = WTERMSIG(status);
  }
  return result;
}

void writeJsonString(std::ostream &stream, const std::string &value) {
  constexpr char kHex[] = "0123456789abcdef";
  stream << '"';
  for (unsigned char byte : value) {
    if (byte == '"' || byte == '\\')
      stream << '\\' << static_cast<char>(byte);
    else if (byte < 0x20 || byte >= 0x7f)
      stream << "\\u00" << kHex[byte >> 4] << kHex[byte & 15];
    else
      stream << static_cast<char>(byte);
  }
  stream << '"';
}

void execute(std::ostream &journal, const std::filesystem::path &replay,
             const std::vector<std::string> &arguments, const std::string &id,
             unsigned trial, const std::string &arm, const std::string &mode,
             int query) {
  const bool kSynthetic = id.size() > 2;
  std::ostringstream identity;
  identity << "{\"source\":\"" << id << "\",\"trial\":" << trial
           << ",\"arm\":\"" << arm << "\",\"mode\":\"" << mode
           << "\",\"query\":" << (query < 0 ? "null" : std::to_string(query))
           << ",\"synthetic\":" << (kSynthetic ? "true" : "false");
  const auto kOutcome = run(replay, arguments);
  const char *failure = kOutcome.error;
  if (!failure && (kOutcome.exit_code != 0 || kOutcome.signal))
    failure = "child failed";
  std::vector<std::string> records;
  size_t begin = 0;
  for (size_t end;
       (end = kOutcome.output.find('\n', begin)) != std::string::npos;
       begin = end + 1) {
    auto line = kOutcome.output.substr(begin, end - begin);
    if (line.empty() || line.front() != '{' || line.back() != '}') {
      if (!failure)
        failure = "invalid replay JSON record";
    } else {
      records.push_back(std::move(line));
    }
  }
  if (!failure && begin != kOutcome.output.size())
    failure = "incomplete replay JSON record";
  const size_t kExpected = mode == "build" || mode == "build-bfi" ? 1 : 2;
  if (!failure && records.size() != kExpected)
    failure = "replay record count mismatch";
  std::ostringstream diagnostic;
  diagnostic << "source=" << id << " trial=" << trial << " arm=" << arm
             << " mode=" << mode
             << " query=" << (query < 0 ? "batch" : std::to_string(query))
             << " child_exit=" << kOutcome.exit_code
             << " child_signal=" << kOutcome.signal;
  try {
    for (const auto &record : records) {
      journal << identity.str()
              << (failure ? ",\"status\":\"failed\",\"failed_record\":"
                          : ",\"record\":");
      // Failed evidence is a string, never an analyzer-eligible record object.
      if (failure)
        writeJsonString(journal, record);
      else
        journal << record;
      journal << "}\n";
    }
    if (failure) {
      journal << identity.str()
              << ",\"status\":\"failed\",\"child_exit\":" << kOutcome.exit_code
              << ",\"child_signal\":" << kOutcome.signal << ",\"error\":";
      writeJsonString(journal, failure);
      journal << ",\"stdout\":";
      writeJsonString(journal, kOutcome.output);
      journal << "}\n";
    }
    journal.flush();
    if (!journal)
      throw std::runtime_error("journal failed");
  } catch (const std::exception &) {
    throw std::runtime_error(diagnostic.str() + " campaign journal failed");
  }
  if (failure)
    throw std::runtime_error(diagnostic.str() + " " + failure +
                             "; retained campaign.jsonl has failed evidence");
}

struct Dataset {
  std::string id, parquet, workload;
};

std::vector<Dataset> readDatasets(std::istream &config) {
  const std::array<std::string, 5> kIds{"01", "02", "03", "101", "102"};
  std::array<bool, 5> seen{};
  std::vector<Dataset> datasets;
  for (Dataset dataset; config >> dataset.id;) {
    const auto kFound = std::find(kIds.begin(), kIds.end(), dataset.id);
    if (kFound == kIds.end() || seen[kFound - kIds.begin()])
      throw std::runtime_error("dataset identity invalid or duplicated");
    if (!(config >> dataset.parquet >> dataset.workload))
      throw std::runtime_error("incomplete dataset configuration");
    seen[kFound - kIds.begin()] = true;
    datasets.push_back(std::move(dataset));
  }
  if (!config.eof() || datasets.size() != kIds.size())
    throw std::runtime_error(
        "campaign requires exact datasets 01/02/03/101/102");
  return datasets;
}

void publishVerification(const std::filesystem::path &output) {
  const auto kFinal = output / "verification.json";
  auto temporary = (output / ".verification.json.XXXXXX").string();
  const int kFd = mkstemp(temporary.data());
  if (kFd < 0)
    throw std::system_error(errno, std::generic_category(),
                            "verification tempfile failed");
  FILE *file = fdopen(kFd, "wb");
  if (!file) {
    const int kError = errno;
    close(kFd);
    unlink(temporary.c_str());
    throw std::system_error(kError, std::generic_category(),
                            "verification stream failed");
  }
  try {
    if (fwrite(kVerification, 1, sizeof(kVerification) - 1, file) !=
        sizeof(kVerification) - 1)
      throw std::runtime_error("verification write failed");
    if (fflush(file))
      throw std::runtime_error("verification flush failed");
    const int kClosed = fclose(file);
    file = nullptr;
    if (kClosed)
      throw std::runtime_error("verification close failed");
    if (rename(temporary.c_str(), kFinal.c_str()))
      throw std::system_error(errno, std::generic_category(),
                              "verification rename failed");
  } catch (...) {
    if (file)
      fclose(file);
    unlink(temporary.c_str());
    throw;
  }
}
} // namespace

#ifndef FOUR_COLUMN_CAMPAIGN_TEST
int main(int argc, char **argv) try {
  if (argc != 3)
    throw std::runtime_error("usage: campaign INPUT OUTPUT");
  const std::filesystem::path input(argv[1]), output(argv[2]);
  cpu_set_t cpus;
  CPU_ZERO(&cpus);
  CPU_SET(8, &cpus);
  if (sched_setaffinity(0, sizeof(cpus), &cpus))
    throw std::runtime_error("CPU 8 lease unavailable");
  const auto kReplay =
      std::filesystem::canonical(argv[0]).parent_path() / "replay";
  std::ifstream config(input / "datasets.txt");
  config.exceptions(std::ios::badbit);
  if (!config)
    throw std::runtime_error("missing dataset configuration");
  const auto kDatasets = readDatasets(config);
  std::ofstream result(output / "campaign.jsonl");
  result.exceptions(std::ios::badbit | std::ios::failbit);
  for (const auto &dataset : kDatasets) {
    const auto &kId = dataset.id;
    const auto &kParquet = dataset.parquet;
    const auto &kWorkload = dataset.workload;
    bw_workload work{};
    const std::unique_ptr<bw_workload, decltype(&bw_free)> kWork(&work,
                                                                 bw_free);
    if (!bw_load((kWorkload + "/workload.bin").c_str(), &work))
      throw std::runtime_error("workload rejected");
    const bool kSynthetic = kId.size() > 2;
    auto invoke = [&](unsigned trial, const std::string &arm,
                      const std::string &mode, int query) {
      const auto kSidecar = output / (kId + (arm == "bfi" ? ".bfi" : ".fidx"));
      std::vector<std::string> args{mode, kParquet, kWorkload, "--sidecar",
                                    kSidecar.string()};
      if (query >= 0) {
        args.push_back("--query");
        args.push_back(std::to_string(query));
      }
      execute(result, kReplay, args, kId, trial, arm, mode, query);
    };
    // Alternating paired builds on exactly the same four compressed chunks.
    for (unsigned trial = 0; trial < (kSynthetic ? 1U : 3U); ++trial) {
      const std::array<std::string, 2> arms =
          trial % 2 ? std::array<std::string, 2>{"bfi", "fidx"}
                    : std::array<std::string, 2>{"fidx", "bfi"};
      for (const auto &arm : arms)
        invoke(trial, arm, arm == "bfi" ? "build-bfi" : "build", -1);
    }
    for (unsigned trial = 0; trial < (kSynthetic ? 1U : 3U); ++trial) {
      for (int query = -1; query < static_cast<int>(work.query_count);
           ++query) {
        const std::array<std::string, 3> arms =
            trial % 2 ? std::array<std::string, 3>{"bfi", "fidx", "scan"}
                      : std::array<std::string, 3>{"scan", "fidx", "bfi"};
        for (const auto &arm : arms)
          invoke(trial, arm,
                 arm == "bfi" ? "bfi" : arm == "scan" ? "scan" : "indexed",
                 query);
      }
    }
  }
  result.close();
  publishVerification(output);
  return 0;
} catch (const std::exception &error) {
  std::cerr << "four-column-campaign: " << error.what() << '\n';
  return 1;
}
#endif
