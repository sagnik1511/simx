#ifndef SIMX_SESSION_JOURNAL_HPP
#define SIMX_SESSION_JOURNAL_HPP

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <thread>

namespace simx {

// Same-host journal format. The first word identifies the format version.
// Every record has a kind tag followed by 19 unsigned 64-bit fields.
enum class JournalKind : std::uint64_t { Open = 1, Contract, Order, Trade, Quote, Close, Participant };

struct JournalRecord {
  JournalKind kind;
  std::array<std::uint64_t, 19> fields;
};

class SessionJournal {
public:
  explicit SessionJournal(const std::filesystem::path &path);
  SessionJournal(const SessionJournal &) = delete;
  SessionJournal &operator=(const SessionJournal &) = delete;
  ~SessionJournal();

  void append(const JournalRecord &record);
  void finish();

private:
  void writeRecords() noexcept;
  void stop();

  static constexpr std::size_t capacity = 8192;
  std::unique_ptr<JournalRecord[]> records_;
  int fd_;
  alignas(128) std::atomic<std::uint64_t> head_{};
  alignas(128) std::atomic<std::uint64_t> tail_{};
  alignas(128) std::atomic<bool> stopping_{};
  std::atomic<int> error_{};
  std::thread writer_;
};

} // namespace simx

#endif
