#include "../include/ipc/orderChannel.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <new>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace simx::ipc {
namespace {

template <typename Record>
constexpr std::uint32_t channelMagic =
    std::is_same_v<Record, OrderCommand> ? 0x53494d58
    : std::is_same_v<Record, OrderEvent> ? 0x53494d45
                                         : 0x53494d4d;
template <typename Record>
constexpr std::uint32_t channelVersion =
    std::is_same_v<Record, MarketData>     ? 5
    : std::is_same_v<Record, OrderCommand> ? 5
                                           : 3;
static_assert((OrderChannel::capacity & (OrderChannel::capacity - 1)) == 0);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

int openSharedObject() {
  static std::atomic<unsigned> nextId{0};
  char name[32];
  for (;;) {
    std::snprintf(name, sizeof(name), "/simx-%x-%x",
                  static_cast<unsigned>(getpid()), nextId.fetch_add(1, std::memory_order_relaxed));
    const int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
      // Peers attach through a descriptor shared after initialization.
      if (shm_unlink(name) == 0) {
        return fd;
      }
      const int error = errno;
      close(fd);
      throw std::system_error(error, std::generic_category(), "shm_unlink");
    }
    if (errno != EEXIST) {
      throw std::system_error(errno, std::generic_category(), "shm_open");
    }
  }
}

template <typename Record>
struct RingState {
  std::uint32_t magic{};
  std::atomic<std::uint32_t> version{0};
  std::uint32_t capacity{};
  std::uint32_t recordSize{};
  alignas(128) std::atomic<std::uint64_t> writePosition{0};
  alignas(128) std::atomic<std::uint64_t> readPosition{0};
  alignas(128) std::array<Record, SharedRing<Record>::capacity> records{};
};

struct SharedQuote {
  std::atomic<std::uint64_t> eventNs{0};
  std::atomic<std::uint64_t> price{0};
  std::atomic<std::uint64_t> quantity{0};
  std::atomic<std::uint64_t> askPrice{0};
  std::atomic<std::uint64_t> askQuantity{0};
};

} // namespace

template <typename Record>
struct SharedRing<Record>::State : RingState<Record> {};

template <>
struct SharedRing<OrderCommand>::State : RingState<OrderCommand> {
  alignas(128) std::array<std::uint32_t, maxPartitionParticipants> participants{};
  std::atomic<std::uint32_t> participantCount{0};
  alignas(128) std::atomic<bool> wakeEnabled{false};
  std::atomic<bool> wakeArmed{false};
};

template <>
struct SharedRing<MarketData>::State : RingState<MarketData> {
  alignas(128) std::atomic<std::uint64_t> snapshotVersion{0};
  std::atomic<std::uint64_t> watermark{0};
  std::array<SharedQuote, INSTRUMENT_REGISTRY_SIZE> quotes{};
  alignas(128) std::atomic<bool> wakeArmed{false};
};

template <typename Record>
SharedRing<Record>::SharedRing(int descriptor, State *state) noexcept
    : descriptor_(descriptor), state_(state) {}

template <typename Record>
SharedRing<Record>::SharedRing(SharedRing &&other) noexcept
    : descriptor_(std::exchange(other.descriptor_, -1)),
      state_(std::exchange(other.state_, nullptr)) {}

template <typename Record>
SharedRing<Record>::~SharedRing() {
  if (state_ != nullptr) {
    munmap(state_, sizeof(State));
    close(descriptor_);
  }
}

template <typename Record>
std::size_t SharedRing<Record>::backingSize() {
  const long pageSize = sysconf(_SC_PAGESIZE);
  if (pageSize <= 0) {
    throw std::runtime_error("Cannot determine shared-memory page size");
  }
  // Round explicitly so the descriptor size checks agree on macOS and Linux.
  const auto page = static_cast<std::size_t>(pageSize);
  return ((sizeof(State) + page - 1) / page) * page;
}

template <typename Record>
SharedRing<Record> SharedRing<Record>::map(int descriptor) {
  void *region = mmap(nullptr, sizeof(State), PROT_READ | PROT_WRITE, MAP_SHARED,
                      descriptor, 0);
  if (region == MAP_FAILED) {
    const int error = errno;
    close(descriptor);
    throw std::system_error(error, std::generic_category(), "mmap order channel");
  }
  return SharedRing(descriptor, static_cast<State *>(region));
}

template <typename Record>
SharedRing<Record> SharedRing<Record>::create() {
  const auto size = backingSize();
  const int fd = openSharedObject();
  if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
    const int error = errno;
    close(fd);
    throw std::system_error(error, std::generic_category(), "ftruncate order channel");
  }

  auto channel = map(fd);
  channel.state_ = ::new (channel.state_) State{};
  channel.state_->magic = channelMagic<Record>;
  channel.state_->capacity = capacity;
  channel.state_->recordSize = sizeof(Record);
  channel.state_->version.store(channelVersion<Record>, std::memory_order_release);
  return channel;
}

template <typename Record>
SharedRing<Record> SharedRing<Record>::attach(int descriptor) {
  struct stat fileInfo {};
  if (fstat(descriptor, &fileInfo) != 0) {
    throw std::system_error(errno, std::generic_category(), "fstat order channel");
  }
  if (fileInfo.st_size != static_cast<off_t>(backingSize())) {
    throw std::invalid_argument("Unexpected SHM order channel size");
  }

  const int copy = fcntl(descriptor, F_DUPFD_CLOEXEC, 0);
  if (copy < 0) {
    throw std::system_error(errno, std::generic_category(), "duplicate order channel descriptor");
  }
  auto channel = map(copy);
  const auto &header = *channel.state_;
  if (header.version.load(std::memory_order_acquire) != channelVersion<Record> || header.magic != channelMagic<Record> ||
      header.capacity != capacity || header.recordSize != sizeof(Record)) {
    throw std::invalid_argument("Incompatible SHM order channel");
  }
  return channel;
}

template <typename Record>
bool SharedRing<Record>::trySend(const Record &record) noexcept {
  auto &state = *state_;
  const auto write = state.writePosition.load(std::memory_order_relaxed);
  if (write - state.readPosition.load(std::memory_order_acquire) == capacity) {
    return false;
  }

  state.records[write & (capacity - 1)] = record;
  state.writePosition.store(write + 1, std::memory_order_release);
  return true;
}

template <typename Record>
bool SharedRing<Record>::tryReceive(Record &record) noexcept {
  auto &state = *state_;
  const auto read = state.readPosition.load(std::memory_order_relaxed);
  if (read == state.writePosition.load(std::memory_order_acquire)) {
    return false;
  }

  record = state.records[read & (capacity - 1)];
  state.readPosition.store(read + 1, std::memory_order_release);
  return true;
}

template <typename Record>
std::size_t SharedRing<Record>::trySend(const Record *records,
                                        std::size_t count) noexcept {
  auto &state = *state_;
  const auto write = state.writePosition.load(std::memory_order_relaxed);
  const auto pending =
      write - state.readPosition.load(std::memory_order_acquire);
  const auto sent =
      std::min(count, capacity - static_cast<std::size_t>(pending));
  if (sent == 0) {
    return 0;
  }
  const auto index = write & (capacity - 1);
  const auto contiguous =
      std::min(sent, capacity - static_cast<std::size_t>(index));
  std::copy_n(records, contiguous, state.records.data() + index);
  std::copy_n(records + contiguous, sent - contiguous, state.records.data());
  state.writePosition.store(write + sent, std::memory_order_release);
  return sent;
}

template <typename Record>
std::size_t SharedRing<Record>::tryReceive(Record *records, std::size_t count,
                                           std::size_t minimum) noexcept {
  auto &state = *state_;
  const auto read = state.readPosition.load(std::memory_order_relaxed);
  const auto pending =
      state.writePosition.load(std::memory_order_acquire) - read;
  const auto received = std::min(count, static_cast<std::size_t>(pending));
  if (received == 0 || received < minimum) {
    return 0;
  }
  const auto index = read & (capacity - 1);
  const auto contiguous =
      std::min(received, capacity - static_cast<std::size_t>(index));
  std::copy_n(state.records.data() + index, contiguous, records);
  std::copy_n(state.records.data(), received - contiguous,
              records + contiguous);
  state.readPosition.store(read + received, std::memory_order_release);
  return received;
}

void enableOrderWake(OrderChannel &channel) noexcept {
  channel.state_->wakeEnabled.store(true, std::memory_order_release);
}

bool armOrderWake(OrderChannel &channel) noexcept {
  auto &state = *channel.state_;
  if (!state.wakeEnabled.load(std::memory_order_acquire)) {
    return false;
  }
  // Pair with the producer's exchange, then check for a command already
  // published.
  state.wakeArmed.exchange(true, std::memory_order_acq_rel);
  if (state.writePosition.load(std::memory_order_acquire) !=
      state.readPosition.load(std::memory_order_relaxed)) {
    state.wakeArmed.exchange(false, std::memory_order_acq_rel);
    return false;
  }
  return true;
}

bool takeOrderWake(OrderChannel &channel) noexcept {
  return channel.state_->wakeArmed.exchange(false, std::memory_order_acq_rel);
}

void setOrderParticipants(OrderChannel &channel, const std::vector<std::uint32_t> &participants) {
  auto &state = *channel.state_;
  if (participants.size() > state.participants.size()) {
    throw std::invalid_argument("Too many order channel participants");
  }
  std::copy(participants.begin(), participants.end(), state.participants.begin());
  state.participantCount.store(static_cast<std::uint32_t>(participants.size()),
                               std::memory_order_release);
}

ParticipantSlot findParticipantSlot(const OrderChannel &channel, std::uint32_t participant) noexcept {
  const auto &state = *channel.state_;
  const auto begin = state.participants.begin();
  const auto end = begin + state.participantCount.load(std::memory_order_acquire);
  const auto found = std::find(begin, end, participant);
  return found == end ? invalidParticipantSlot : static_cast<ParticipantSlot>(found - begin);
}

bool commitMarketData(MarketDataChannel &channel, std::uint64_t sequence,
                      const MarketData *changedQuote) noexcept {
  auto &state = *channel.state_;
  const auto version = state.snapshotVersion.load(std::memory_order_relaxed);
  state.snapshotVersion.store(version + 1, std::memory_order_relaxed);
  if (changedQuote) {
    auto &quote = state.quotes[changedQuote->instrumentId];
    quote.eventNs.store(changedQuote->eventNs, std::memory_order_release);
    quote.price.store(changedQuote->price, std::memory_order_release);
    quote.quantity.store(changedQuote->quantity, std::memory_order_release);
    quote.askPrice.store(changedQuote->askPrice, std::memory_order_release);
    quote.askQuantity.store(changedQuote->askQuantity, std::memory_order_release);
  }
  state.watermark.store(sequence, std::memory_order_release);
  state.snapshotVersion.store(version + 2, std::memory_order_release);
  return state.wakeArmed.exchange(false, std::memory_order_acq_rel);
}

bool armMarketWake(MarketDataChannel &channel, std::uint64_t sequence) noexcept {
  auto &state = *channel.state_;
  // The paired exchanges order arming against publishing. If the publisher
  // committed first, this read sees its release before checking for work.
  state.wakeArmed.exchange(true, std::memory_order_acq_rel);
  const auto read = state.readPosition.load(std::memory_order_relaxed);
  if (state.writePosition.load(std::memory_order_acquire) != read ||
      state.watermark.load(std::memory_order_acquire) > sequence) {
    disarmMarketWake(channel);
    return false;
  }
  return true;
}

void disarmMarketWake(MarketDataChannel &channel) noexcept {
  // Preserve a commit's release ordering when clearing the flag before rearming.
  channel.state_->wakeArmed.exchange(false, std::memory_order_acq_rel);
}

std::uint64_t marketWatermark(const MarketDataChannel &channel) noexcept {
  return channel.state_->watermark.load(std::memory_order_acquire);
}

bool tryReadQuoteSnapshot(const MarketDataChannel &channel, QuoteSnapshot &snapshot) noexcept {
  const auto &state = *channel.state_;
  const auto version = state.snapshotVersion.load(std::memory_order_acquire);
  if (version & 1) {
    return false;
  }

  QuoteSnapshot candidate{};
  candidate.sequence = state.watermark.load(std::memory_order_acquire);
  for (std::uint16_t instrument = 0; instrument < candidate.quotes.size(); ++instrument) {
    const auto &shared = state.quotes[instrument];
    auto &quote = candidate.quotes[instrument];
    quote.eventNs = shared.eventNs.load(std::memory_order_acquire);
    quote.price = shared.price.load(std::memory_order_acquire);
    quote.quantity = shared.quantity.load(std::memory_order_acquire);
    quote.askPrice = shared.askPrice.load(std::memory_order_acquire);
    quote.askQuantity = shared.askQuantity.load(std::memory_order_acquire);
    quote.instrumentId = instrument;
    quote.type = MarketEventType::Quote;
  }
  // Any field observed from a newer write also orders that write's odd version
  // before this check, even when the writer has not completed the update yet.
  if (state.snapshotVersion.load(std::memory_order_acquire) != version) {
    return false;
  }
  snapshot = candidate;
  return true;
}

template class SharedRing<OrderCommand>;
template class SharedRing<OrderEvent>;
template class SharedRing<MarketData>;

} // namespace simx::ipc
