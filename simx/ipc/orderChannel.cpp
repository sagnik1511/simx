#include "../include/ipc/orderChannel.hpp"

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

constexpr std::uint32_t magic = 0x53494d58;
constexpr std::uint32_t version = 2;
static_assert((OrderChannel::capacity & (OrderChannel::capacity - 1)) == 0);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(std::atomic<std::uint32_t>::is_always_lock_free);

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

} // namespace

struct OrderChannel::State {
  std::uint32_t magic{};
  std::atomic<std::uint32_t> version{0};
  std::uint32_t capacity{};
  std::uint32_t commandSize{};
  alignas(128) std::atomic<std::uint64_t> writePosition{0};
  alignas(128) std::atomic<std::uint64_t> readPosition{0};
  alignas(128) std::array<OrderCommand, OrderChannel::capacity> commands{};
};

OrderChannel::OrderChannel(int descriptor, State *state) noexcept
    : descriptor_(descriptor), state_(state) {}

OrderChannel::OrderChannel(OrderChannel &&other) noexcept
    : descriptor_(std::exchange(other.descriptor_, -1)),
      state_(std::exchange(other.state_, nullptr)) {}

OrderChannel::~OrderChannel() {
  if (state_ != nullptr) {
    munmap(state_, sizeof(State));
    close(descriptor_);
  }
}

std::size_t OrderChannel::backingSize() {
  const long pageSize = sysconf(_SC_PAGESIZE);
  if (pageSize <= 0) {
    throw std::runtime_error("Cannot determine shared-memory page size");
  }
  // Round explicitly so the descriptor size checks agree on macOS and Linux.
  const auto page = static_cast<std::size_t>(pageSize);
  return ((sizeof(State) + page - 1) / page) * page;
}

OrderChannel OrderChannel::map(int descriptor) {
  void *region = mmap(nullptr, sizeof(State), PROT_READ | PROT_WRITE, MAP_SHARED,
                      descriptor, 0);
  if (region == MAP_FAILED) {
    const int error = errno;
    close(descriptor);
    throw std::system_error(error, std::generic_category(), "mmap order channel");
  }
  return OrderChannel(descriptor, static_cast<State *>(region));
}

OrderChannel OrderChannel::create() {
  const auto size = backingSize();
  const int fd = openSharedObject();
  if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
    const int error = errno;
    close(fd);
    throw std::system_error(error, std::generic_category(), "ftruncate order channel");
  }

  auto channel = map(fd);
  channel.state_ = ::new (channel.state_) State{};
  channel.state_->magic = magic;
  channel.state_->capacity = capacity;
  channel.state_->commandSize = sizeof(OrderCommand);
  channel.state_->version.store(version, std::memory_order_release);
  return channel;
}

OrderChannel OrderChannel::attach(int descriptor) {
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
  if (header.version.load(std::memory_order_acquire) != version || header.magic != magic ||
      header.capacity != capacity || header.commandSize != sizeof(OrderCommand)) {
    throw std::invalid_argument("Incompatible SHM order channel");
  }
  return channel;
}

bool OrderChannel::trySend(const OrderCommand &command) noexcept {
  auto &state = *state_;
  const auto write = state.writePosition.load(std::memory_order_relaxed);
  if (write - state.readPosition.load(std::memory_order_acquire) == capacity) {
    return false;
  }

  state.commands[write & (capacity - 1)] = command;
  state.writePosition.store(write + 1, std::memory_order_release);
  return true;
}

bool OrderChannel::tryReceive(OrderCommand &command) noexcept {
  auto &state = *state_;
  const auto read = state.readPosition.load(std::memory_order_relaxed);
  if (read == state.writePosition.load(std::memory_order_acquire)) {
    return false;
  }

  command = state.commands[read & (capacity - 1)];
  state.readPosition.store(read + 1, std::memory_order_release);
  return true;
}

} // namespace simx::ipc
