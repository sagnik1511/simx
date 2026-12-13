#ifndef SIMX_PARTITION_SNAPSHOT_HPP
#define SIMX_PARTITION_SNAPSHOT_HPP

#include "../ds.hpp"
#include "../instrRegistry.hpp"
#include "../participantSlot.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string_view>
#include <vector>

namespace simx {

class PartitionSnapshot {
public:
  PartitionSnapshot(const std::filesystem::path &path, std::string_view date,
                    const std::vector<std::uint32_t> &participants);
  PartitionSnapshot(const PartitionSnapshot &) = delete;
  PartitionSnapshot &operator=(const PartitionSnapshot &) = delete;
  ~PartitionSnapshot();

  bool matchesParticipant(ParticipantSlot slot, std::uint32_t participant) const noexcept {
    return slot < participants_.size() && participants_[slot] == participant;
  }
  void openingPrice(std::uint16_t instrument, std::uint64_t price);
  void setSessionState(std::uint64_t state);
  void beginFills();
  void recordFill(const Trade &trade, std::uint16_t instrument,
                  ParticipantSlot buyer, ParticipantSlot seller);
  void endFills();

private:
  std::vector<std::uint32_t> participants_;
  std::atomic<std::uint64_t> *cells_{};
  std::size_t size_{};
  int fd_{-1};
};

} // namespace simx

// 0: success, 1: unavailable/invalid, 2: concurrent update, 3: unknown participant.
// participant == 0 reads the public snapshot. Each instrument has six columns:
// LTP, traded quantity, traded value, last trade time, bought quantity, sold quantity.
extern "C" int simx_read_partition(const char *path, unsigned date, unsigned participant,
                                   std::uint64_t *rows, std::uint64_t *state);
extern "C" int simx_instrument_id(const char *symbol);
extern "C" unsigned simx_instrument_count();

#endif
