#include "simx/include/services/sessionJournal.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <system_error>
#include <unistd.h>

namespace {

constexpr std::uint64_t journalFormat = 0x53494d584a000001;
static_assert(sizeof(simx::JournalRecord) == 20 * sizeof(std::uint64_t));

int writeAll(int fd, const void *source, std::size_t size) noexcept {
  auto *bytes = static_cast<const char *>(source);
  while (size != 0) {
    const auto count = write(fd, bytes, size);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return count ? errno : EIO;
    }
    size -= static_cast<std::size_t>(count);
    bytes += count;
  }
  return 0;
}

} // namespace

namespace simx {

SessionJournal::SessionJournal(const std::filesystem::path &path)
    : records_(std::make_unique<JournalRecord[]>(capacity)),
      fd_(open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600)) {
  if (fd_ < 0) {
    throw std::system_error(errno, std::generic_category(), "Open partition history journal");
  }
  try {
    if (const int error = writeAll(fd_, &journalFormat, sizeof(journalFormat))) {
      throw std::system_error(error, std::generic_category(), "Write history journal header");
    }
    writer_ = std::thread(&SessionJournal::writeRecords, this);
  } catch (...) {
    close(fd_);
    unlink(path.c_str());
    throw;
  }
}

SessionJournal::~SessionJournal() {
  stop();
  close(fd_);
}

void SessionJournal::append(const JournalRecord &record) {
  const auto head = head_.load(std::memory_order_relaxed);
  for (;;) {
    if (const int error = error_.load(std::memory_order_acquire)) {
      throw std::system_error(error, std::generic_category(), "Write partition history journal");
    }
    if (head - tail_.load(std::memory_order_acquire) < capacity) {
      break;
    }
    std::this_thread::yield();
  }
  records_[head % capacity] = record;
  head_.store(head + 1, std::memory_order_release);
}

void SessionJournal::writeRecords() noexcept {
  auto tail = tail_.load(std::memory_order_relaxed);
  for (;;) {
    const bool stopping = stopping_.load(std::memory_order_acquire);
    const auto head = head_.load(std::memory_order_acquire);
    if (head == tail) {
      if (stopping) {
        int result;
        do {
          result = fsync(fd_);
        } while (result != 0 && errno == EINTR);
        if (result != 0) {
          error_.store(errno, std::memory_order_release);
        }
        return;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      continue;
    }
    const auto index = tail % capacity;
    const auto count = std::min<std::uint64_t>(head - tail, capacity - index);
    if (const int error = writeAll(fd_, records_.get() + index, count * sizeof(JournalRecord))) {
      error_.store(error, std::memory_order_release);
      return;
    }
    tail += count;
    tail_.store(tail, std::memory_order_release);
  }
}

void SessionJournal::stop() {
  stopping_.store(true, std::memory_order_release);
  if (writer_.joinable()) {
    writer_.join();
  }
}

void SessionJournal::finish() {
  stop();
  if (const int error = error_.load(std::memory_order_acquire)) {
    throw std::system_error(error, std::generic_category(), "Flush partition history journal");
  }
}

} // namespace simx
