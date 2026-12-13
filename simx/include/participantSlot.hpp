#ifndef SIMX_PARTICIPANT_SLOT_HPP
#define SIMX_PARTICIPANT_SLOT_HPP

#include <cstddef>
#include <cstdint>
#include <limits>

namespace simx {

using ParticipantSlot = std::uint16_t;
inline constexpr auto invalidParticipantSlot =
    std::numeric_limits<ParticipantSlot>::max();
inline constexpr std::size_t maxPartitionParticipants = 4096;
static_assert(maxPartitionParticipants <= invalidParticipantSlot);

} // namespace simx

#endif
