#ifndef UTILS_TIME_HPP
#define UTILS_TIME_HPP

#include <chrono>
#include <cstdint>

inline uint64_t nowNano() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

#endif