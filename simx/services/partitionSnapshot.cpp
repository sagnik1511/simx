#include "simx/include/services/partitionSnapshot.hpp"

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <new>
#include <stdexcept>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <unordered_set>

namespace {

using Cell = std::atomic<std::uint64_t>;
static_assert(Cell::is_always_lock_free);
constexpr std::uint64_t format = 0x53494d5853540001;
constexpr std::size_t header = 5; // format, date, row count, sequence, session state
constexpr std::size_t publicWidth = 4;
constexpr std::size_t accountWidth = 2;
constexpr std::size_t instruments = INSTRUMENT_REGISTRY_SIZE;
constexpr std::size_t publicEnd = header + instruments * publicWidth;
constexpr std::size_t accountStride = 1 + instruments * accountWidth;

constexpr std::size_t accountRow(std::size_t slot) noexcept {
  return publicEnd + slot * accountStride;
}

std::size_t bytes(std::size_t participants) {
  return accountRow(participants) * sizeof(Cell);
}

std::uint64_t read(const Cell *cells, std::size_t index) {
  return cells[index].load(std::memory_order_relaxed);
}

void add(Cell &cell, __uint128_t increment) {
  const auto max = std::numeric_limits<std::uint64_t>::max();
  const auto sum = static_cast<__uint128_t>(cell.load(std::memory_order_relaxed)) + increment;
  cell.store(static_cast<std::uint64_t>(std::min<__uint128_t>(sum, max)),
             std::memory_order_relaxed);
}

struct ReadMapping {
  Cell *cells;
  std::size_t size;
  ~ReadMapping() { munmap(cells, size); }
};

} // namespace

namespace simx {

PartitionSnapshot::PartitionSnapshot(const std::filesystem::path &path, std::string_view date,
                                     const std::vector<std::uint32_t> &participants)
    : participants_(participants) {
  if (participants.empty() || participants.size() > maxPartitionParticipants) {
    throw std::invalid_argument("Partition requires 1 through 4096 participants");
  }
  const auto tradingDate = std::stoul(std::string(date));
  std::unordered_set<std::uint32_t> ids;
  ids.reserve(participants.size());
  for (const auto participant : participants) {
    if (!participant || !ids.insert(participant).second) {
      throw std::invalid_argument("Invalid or duplicate participant");
    }
  }

  size_ = bytes(participants.size());
  const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    throw std::system_error(errno, std::generic_category(), "Create new partition snapshot");
  }
  void *storage = MAP_FAILED;
  if (flock(fd, LOCK_EX | LOCK_NB) == 0 && ftruncate(fd, static_cast<off_t>(size_)) == 0) {
    storage = mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  }
  const auto error = errno;
  if (storage == MAP_FAILED) {
    close(fd);
    unlink(path.c_str());
    throw std::system_error(error, std::generic_category(), "Map partition snapshot");
  }

  fd_ = fd;
  cells_ = static_cast<Cell *>(storage);
  for (std::size_t index = 0; index < size_ / sizeof(Cell); ++index) {
    new (&cells_[index]) Cell{0};
  }
  cells_[1].store(tradingDate, std::memory_order_relaxed);
  cells_[2].store(participants.size(), std::memory_order_relaxed);
  for (std::size_t slot = 0; slot < participants.size(); ++slot) {
    cells_[accountRow(slot)].store(participants[slot], std::memory_order_relaxed);
  }
}

PartitionSnapshot::~PartitionSnapshot() {
  munmap(cells_, size_);
  close(fd_);
}

void PartitionSnapshot::openingPrice(std::uint16_t instrument, std::uint64_t price) {
  cells_[header + instrument * publicWidth].store(price, std::memory_order_relaxed);
}

void PartitionSnapshot::setSessionState(std::uint64_t state) {
  cells_[4].store(state, std::memory_order_release);
  if (state == 1) {
    cells_[0].store(format, std::memory_order_release);
  }
}

void PartitionSnapshot::beginFills() {
  cells_[3].fetch_add(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
}

void PartitionSnapshot::endFills() {
  cells_[3].fetch_add(1, std::memory_order_release);
}

void PartitionSnapshot::recordFill(const Trade &trade, std::uint16_t instrument,
                                  ParticipantSlot buyer, ParticipantSlot seller) {
  const auto index = header + instrument * publicWidth;
  cells_[index].store(trade.price, std::memory_order_relaxed);
  add(cells_[index + 1], trade.quantity);
  add(cells_[index + 2], static_cast<__uint128_t>(trade.price) * trade.quantity);
  cells_[index + 3].store(trade.ts, std::memory_order_relaxed);
  add(cells_[accountRow(buyer) + 1 + instrument * accountWidth], trade.quantity);
  add(cells_[accountRow(seller) + 2 + instrument * accountWidth], trade.quantity);
}

} // namespace simx

extern "C" int simx_read_partition(const char *path, unsigned date, unsigned participant,
                                   std::uint64_t *rows, std::uint64_t *state) {
  const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return 1;
  }
  struct stat info {};
  const bool valid = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) &&
      info.st_uid == geteuid() && !(info.st_mode & (S_IRWXG | S_IRWXO)) &&
      info.st_size >= static_cast<off_t>(bytes(1)) &&
      info.st_size <= static_cast<off_t>(bytes(simx::maxPartitionParticipants));
  void *storage = valid ? mmap(nullptr, info.st_size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
  // A reader can take the file lock only after the writer's descriptor closes.
  const bool writerStopped = storage != MAP_FAILED && flock(fd, LOCK_SH | LOCK_NB) == 0;
  close(fd);
  if (storage == MAP_FAILED) {
    return 1;
  }
  const ReadMapping mapping{static_cast<Cell *>(storage), static_cast<std::size_t>(info.st_size)};
  const auto *cells = mapping.cells;
  if (cells[0].load(std::memory_order_acquire) != format || read(cells, 1) != date) {
    return 1;
  }
  const auto count = read(cells, 2);
  if (!count || count > simx::maxPartitionParticipants || bytes(count) != mapping.size) {
    return 1;
  }

  std::size_t account = 0;
  if (participant) {
    for (std::size_t i = 0; i < count; ++i) {
      const auto base = publicEnd + i * accountStride;
      if (read(cells, base) == participant) {
        account = base + 1;
        break;
      }
    }
    if (!account) {
      return 3;
    }
  }
  for (unsigned attempt = 0; attempt < 12; ++attempt) {
    const auto version = cells[3].load(std::memory_order_acquire);
    if (version & 1) {
      continue;
    }
    *state = cells[4].load(std::memory_order_acquire);
    if (writerStopped && *state == 1) {
      *state = 3;
    }
    for (std::size_t i = 0; i < instruments; ++i) {
      for (std::size_t field = 0; field < publicWidth; ++field) {
        rows[i * 6 + field] = read(cells, header + i * publicWidth + field);
      }
      rows[i * 6 + 4] = account ? read(cells, account + i * accountWidth) : 0;
      rows[i * 6 + 5] = account ? read(cells, account + i * accountWidth + 1) : 0;
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    if (cells[3].load(std::memory_order_relaxed) == version) {
      return 0;
    }
  }
  return 2;
}

extern "C" int simx_instrument_id(const char *symbol) {
  const auto found = std::find(INSTRUMENT_REGISTRY.begin(), INSTRUMENT_REGISTRY.end(), symbol);
  return found == INSTRUMENT_REGISTRY.end() ? -1 : static_cast<int>(found - INSTRUMENT_REGISTRY.begin());
}

extern "C" unsigned simx_instrument_count() {
  return INSTRUMENT_REGISTRY_SIZE;
}

extern "C" const char *simx_instrument_symbol(unsigned instrument) {
  return instrument < INSTRUMENT_REGISTRY_SIZE ? INSTRUMENT_REGISTRY[instrument].c_str() : nullptr;
}
