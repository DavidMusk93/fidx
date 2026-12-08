// Compile this unit with --wrap for the POSIX calls below; no replay SDK
// needed.
#define FOUR_COLUMN_CAMPAIGN_TEST
#include "campaign.cc"
#include <functional>

namespace {
constexpr char kCold[] = "{\"phase\":\"indexed\",\"cache\":\"cold\"}\n";
constexpr char kWarm[] = "{\"phase\":\"indexed\",\"cache\":\"warm\"}\n";
constexpr char kTail[] = "{\"cache\":\"warm\",\"unfinished\":";

enum class Fault {
  None,
  Open,
  Stream,
  Write,
  Flush,
  Close,
  Rename,
  Pipe,
  Fork,
  Read
};
Fault fault = Fault::None;
bool interrupt_read = false;
bool interrupt_wait = false;
bool observe_publication = false;
std::filesystem::path observed_final;
std::string old_verification;
unsigned tests = 0;

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

std::string readFile(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit);
  check(static_cast<bool>(file), "test file open failed");
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

void writeFile(const std::filesystem::path &path, const std::string &value) {
  std::ofstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  file << value;
  file.close();
}

std::string expectFailure(const std::function<void()> &action) {
  try {
    action();
  } catch (const std::exception &error) {
    return error.what();
  }
  throw std::runtime_error("expected failure was accepted");
}

void checkReaped() {
  int status = 0;
  errno = 0;
  check(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD,
        "child was not reaped");
}

size_t descriptorCount() {
  size_t count = 0;
  for (const auto &entry :
       std::filesystem::directory_iterator("/proc/self/fd")) {
    (void)entry;
    ++count;
  }
  return count;
}

void pass(const char *name) {
  ++tests;
  std::cout << "PASS: " << name << '\n';
}

void checkIdentity(const std::string &message, const std::string &query,
                   int exit_code, int signal) {
  for (const auto &part : {"source=02", "trial=2", "arm=bfi", "mode=bfi"})
    check(message.find(part) != std::string::npos, "missing failure identity");
  check(message.find("query=" + query) != std::string::npos,
        "missing failure query");
  check(message.find("child_exit=" + std::to_string(exit_code)) !=
            std::string::npos,
        "missing child exit");
  check(message.find("child_signal=" + std::to_string(signal)) !=
            std::string::npos,
        "missing child signal");
  check(message.find("unfinished") == std::string::npos,
        "stdout leaked into failure diagnostic");
}
} // namespace

extern "C" int __real_execv(const char *, char *const[]);
extern "C" int __wrap_execv(const char *, char *const arguments[]) {
  // Only the test executable replaces the bundled loader with a helper child.
  return __real_execv(arguments[3], arguments + 3);
}

extern "C" int __real_mkstemp(char *);
extern "C" int __wrap_mkstemp(char *path) {
  if (fault == Fault::Open) {
    errno = EMFILE;
    return -1;
  }
  return __real_mkstemp(path);
}

extern "C" FILE *__real_fdopen(int, const char *);
extern "C" FILE *__wrap_fdopen(int fd, const char *mode) {
  if (fault == Fault::Stream) {
    errno = ENOMEM;
    return nullptr;
  }
  return __real_fdopen(fd, mode);
}

extern "C" size_t __real_fwrite(const void *, size_t, size_t, FILE *);
extern "C" size_t __wrap_fwrite(const void *data, size_t size, size_t count,
                                FILE *file) {
  if (fault == Fault::Write && size == 1 && count) {
    errno = ENOSPC;
    return __real_fwrite(data, size, count - 1, file);
  }
  return __real_fwrite(data, size, count, file);
}

extern "C" int __real_fflush(FILE *);
extern "C" int __wrap_fflush(FILE *file) {
  if (observe_publication)
    check(readFile(observed_final) == old_verification,
          "final receipt changed before flush");
  if (fault == Fault::Flush) {
    errno = ENOSPC;
    return EOF;
  }
  return __real_fflush(file);
}

extern "C" int __real_fclose(FILE *);
extern "C" int __wrap_fclose(FILE *file) {
  const int kResult = __real_fclose(file);
  if (fault == Fault::Close) {
    errno = EIO;
    return EOF;
  }
  return kResult;
}

extern "C" int __real_rename(const char *, const char *);
extern "C" int __wrap_rename(const char *from, const char *to) {
  if (observe_publication) {
    check(std::filesystem::path(from).parent_path() ==
              std::filesystem::path(to).parent_path(),
          "publication tempfile is not in the output directory");
    check(readFile(from) == kVerification, "renamed incomplete verification");
    check(readFile(to) == old_verification, "receipt changed before rename");
  }
  if (fault == Fault::Rename) {
    errno = EACCES;
    return -1;
  }
  return __real_rename(from, to);
}

extern "C" int __real_pipe(int *);
extern "C" int __wrap_pipe(int *fds) {
  if (fault == Fault::Pipe) {
    errno = EMFILE;
    return -1;
  }
  return __real_pipe(fds);
}

extern "C" pid_t __real_fork();
extern "C" pid_t __wrap_fork() {
  if (fault == Fault::Fork) {
    errno = EAGAIN;
    return -1;
  }
  return __real_fork();
}

extern "C" ssize_t __real_read(int, void *, size_t);
extern "C" ssize_t __wrap_read(int fd, void *buffer, size_t size) {
  if (interrupt_read) {
    interrupt_read = false;
    errno = EINTR;
    return -1;
  }
  if (fault == Fault::Read) {
    errno = EIO;
    return -1;
  }
  return __real_read(fd, buffer, size);
}

extern "C" pid_t __real_waitpid(pid_t, int *, int);
extern "C" pid_t __wrap_waitpid(pid_t pid, int *status, int options) {
  if (interrupt_wait) {
    interrupt_wait = false;
    errno = EINTR;
    return -1;
  }
  return __real_waitpid(pid, status, options);
}

int main(int argc, char **argv) try {
  if (argc == 2) {
    const std::string kMode(argv[1]);
    if (kMode == "--child-success") {
      std::cout << kCold << kWarm << std::flush;
      return 0;
    }
    if (kMode == "--child-build") {
      std::cout << "{\"phase\":\"build\"}\n" << std::flush;
      return 0;
    }
    if (kMode == "--child-cold-failure") {
      std::cout << kCold << kTail << std::flush;
      _exit(23);
    }
    if (kMode == "--child-signal") {
      std::cout << kCold << std::flush;
      raise(SIGTERM);
      _exit(99);
    }
    if (kMode == "--child-overflow") {
      const std::string kBlock(8192, 'x');
      for (size_t bytes = 0; bytes < kOutputBound + kBlock.size();
           bytes += kBlock.size())
        std::cout << kBlock;
      std::cout.flush();
      return 0;
    }
    if (kMode == "--child-truncated") {
      std::cout << kCold << "{\"cache\":\"warm\"}" << std::flush;
      return 0;
    }
    if (kMode == "--child-malformed") {
      std::cout << kCold << "not-json\n" << std::flush;
      return 0;
    }
    if (kMode == "--child-short") {
      std::cout << kCold << std::flush;
      return 0;
    }
    if (kMode == "--child-extra") {
      std::cout << kCold << kWarm << kWarm << std::flush;
      return 0;
    }
    if (kMode == "--child-empty")
      return 0;
  }
  check(argc == 3 && std::string(argv[1]) == "--test-root",
        "usage: campaign_test --test-root SCRATCH");
  const auto kSelf = std::filesystem::canonical(argv[0]);
  const std::filesystem::path kRoot(argv[2]);
  std::filesystem::create_directories(kRoot);
  const auto kDescriptors = descriptorCount();

  const auto kFailed = run(kSelf, {"--child-cold-failure"});
  check(kFailed.exit_code == 23 && !kFailed.signal && !kFailed.error,
        "nonzero child outcome lost");
  check(kFailed.output == std::string(kCold) + kTail,
        "cold stdout or partial warm stdout lost");
  checkReaped();
  pass("bounded stdout and nonzero exit returned after cold success");

  const auto kJournal = kRoot / "campaign.jsonl";
  const auto kVerificationPath = kRoot / "verification.json";
  old_verification = "{\"previous\":true}\n";
  writeFile(kVerificationPath, old_verification);
  std::ofstream journal(kJournal);
  journal.exceptions(std::ios::badbit | std::ios::failbit);
  execute(journal, kSelf, {"--child-success"}, "01", 0, "fidx", "indexed", 0);
  const auto kPrior = readFile(kJournal);
  const auto kMessage = expectFailure([&] {
    execute(journal, kSelf, {"--child-cold-failure"}, "02", 2, "bfi", "bfi", 7);
  });
  checkIdentity(kMessage, "7", 23, 0);
  const auto kRetained = readFile(kJournal);
  check(kRetained.compare(0, kPrior.size(), kPrior) == 0,
        "earlier invocation records changed");
  const auto kFailedJournal = kRetained.substr(kPrior.size());
  check(kFailedJournal.find("\"failed_record\":") != std::string::npos &&
            kFailedJournal.find("\\\"cold\\\"") != std::string::npos &&
            kFailedJournal.find("unfinished") != std::string::npos,
        "failed invocation evidence not flushed");
  check(kFailedJournal.find("\"record\":") == std::string::npos &&
            kFailedJournal.find("\"status\":\"failed\"") != std::string::npos,
        "failed evidence has analyzer-eligible record shape");
  check(readFile(kVerificationPath) == old_verification,
        "failed invocation changed verification");
  checkReaped();
  pass("cold partial journal retained, key-free identity, no eligible failed "
       "record");

  const auto kSignalMessage = expectFailure([&] {
    execute(journal, kSelf, {"--child-signal"}, "02", 2, "bfi", "bfi", -1);
  });
  checkIdentity(kSignalMessage, "batch", -1, SIGTERM);
  checkReaped();
  pass("signal outcome with batch identity and retained cold record");

  for (const auto &mode : {"--child-truncated", "--child-malformed",
                           "--child-short", "--child-extra", "--child-empty"}) {
    std::ostringstream failed_journal;
    const auto kError = expectFailure([&] {
      execute(failed_journal, kSelf, {mode}, "02", 2, "bfi", "bfi", 7);
    });
    checkIdentity(kError, "7", 0, 0);
    check(failed_journal.str().find("\"record\":") == std::string::npos,
          "invalid output accepted as successful records");
    checkReaped();
    pass(mode);
  }
  for (const auto &mode : {"--child-success", "--child-cold-failure"}) {
    std::ostringstream broken_journal;
    broken_journal.setstate(std::ios::badbit);
    broken_journal.exceptions(std::ios::failbit);
    const auto kError = expectFailure([&] {
      execute(broken_journal, kSelf, {mode}, "02", 2, "bfi", "bfi", 7);
    });
    checkIdentity(kError, "7", std::string(mode) == "--child-success" ? 0 : 23,
                  0);
    check(kError.find("campaign journal failed") != std::string::npos,
          "journal failure diagnostic lost");
    checkReaped();
    pass("journal errors retain identity after successful or failed child");
  }
  std::ostringstream build_journal;
  execute(build_journal, kSelf, {"--child-build"}, "101", 0, "bfi", "build-bfi",
          -1);
  check(build_journal.str().find("\"record\":{\"phase\":\"build\"}") !=
            std::string::npos,
        "successful generation no longer accepted");
  pass("successful generation record shape preserved");
  journal.close();

  const auto kOverflow = run(kSelf, {"--child-overflow"});
  check(kOverflow.output.size() == kOutputBound && kOverflow.error &&
            kOverflow.exit_code == 0,
        "output cap failed or excess stdout not drained");
  checkReaped();
  pass("output cap drains and reaps without a new timer");

  interrupt_read = true;
  interrupt_wait = true;
  const auto kInterrupted = run(kSelf, {"--child-success"});
  check(!kInterrupted.error && !kInterrupted.exit_code &&
            kInterrupted.output == std::string(kCold) + kWarm,
        "EINTR was not retried");
  checkReaped();
  pass("read and wait EINTR retried");

  const auto kExecFailed = run(kRoot / "missing-replay", {});
  check(kExecFailed.exit_code == 127, "exec failure status lost");
  checkReaped();
  pass("exec failure reaped");
  for (const auto kFault : {Fault::Pipe, Fault::Fork, Fault::Read}) {
    fault = kFault;
    const auto kResult = run(kSelf, {"--child-success"});
    fault = Fault::None;
    check(kResult.error != nullptr, "ordinary process failure accepted");
    checkReaped();
    check(descriptorCount() == kDescriptors,
          "process failure leaked descriptors");
    pass(kFault == Fault::Pipe
             ? "pipe failure"
             : kFault == Fault::Fork ? "fork failure" : "read failure");
  }

  std::istringstream valid(
      "102 parquet workload\n01 parquet workload\n03 parquet workload\n"
      "101 parquet workload\n02 parquet workload\n");
  check(readDatasets(valid).size() == 5, "exact reordered datasets rejected");
  pass("exact dataset identity set accepts any order without loading keys");
  for (const auto &invalid :
       {"01 p w\n02 p w\n03 p w\n101 p w\n101 p w\n",
        "01 p w\n02 p w\n03 p w\n101 p w\n",
        "01 p w\n02 p w\n03 p w\n101 p w\n103 p w\n",
        "1 p w\n02 p w\n03 p w\n101 p w\n102 p w\n",
        "01 p w\n02 p w\n03 p w\n101 p w\n102 p\n",
        "01 p w\n02 p w\n03 p w\n101 p w\n102 p w\n102 p w\n"}) {
    std::istringstream config(invalid);
    expectFailure([&] { readDatasets(config); });
  }
  pass("duplicate, missing, unexpected, nonexact, truncated and extra datasets "
       "rejected");

  std::ostringstream quoted;
  writeJsonString(quoted, std::string("\"\\\n\0\xff", 5));
  check(quoted.str() == "\"\\\"\\\\\\u000a\\u0000\\u00ff\"",
        "failed stdout JSON escaping changed");
  pass("failure stdout string escaped including control and non-ASCII bytes");

  observed_final = kVerificationPath;
  observe_publication = true;
  const auto kSentinel = kRoot / ".verification.json.XXXXXX";
  writeFile(kSentinel, "unrelated exclusive-temp sentinel\n");
  for (const auto kFault : {Fault::Open, Fault::Stream, Fault::Write,
                            Fault::Flush, Fault::Close, Fault::Rename}) {
    fault = kFault;
    const auto kError = expectFailure([&] { publishVerification(kRoot); });
    fault = Fault::None;
    check(kError.find("verification") != std::string::npos,
          "publication error not identified");
    check(readFile(kVerificationPath) == old_verification,
          "publication failure destroyed previous receipt");
    check(readFile(kSentinel) == "unrelated exclusive-temp sentinel\n",
          "exclusive tempfile overwrote an existing file");
    size_t temporary_count = 0;
    for (const auto &entry : std::filesystem::directory_iterator(kRoot))
      if (entry.path().filename().string().find(".verification.json.") == 0)
        ++temporary_count;
    check(temporary_count == 1, "failed publication left a temporary file");
    check(descriptorCount() == kDescriptors,
          "publication failure leaked descriptors");
    pass(kFault == Fault::Open
             ? "atomic publication open failure"
             : kFault == Fault::Stream
                   ? "atomic publication fdopen failure"
                   : kFault == Fault::Write
                         ? "atomic publication short-write failure"
                         : kFault == Fault::Flush
                               ? "atomic publication flush failure"
                               : kFault == Fault::Close
                                     ? "atomic publication close failure"
                                     : "atomic publication rename failure");
  }
  publishVerification(kRoot);
  observe_publication = false;
  check(readFile(kVerificationPath) == kVerification,
        "complete verification not atomically replaced");
  check(descriptorCount() == kDescriptors,
        "successful publication leaked descriptors");
  pass("checked same-directory publication preserves old object until rename");
  std::cout << "PASS: " << tests << " targeted native tests\n";
  return 0;
} catch (const std::exception &error) {
  std::cerr << "FAIL: " << error.what() << '\n';
  return 1;
}
