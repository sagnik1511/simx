#ifndef SIMX_PARTITION_CONFIG_HPP
#define SIMX_PARTITION_CONFIG_HPP

#include <charconv>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace simx {

template <typename Id>
std::vector<Id> parseIds(std::string_view list, Id minimum, Id maximum) {
  std::vector<Id> ids;
  for (;;) {
    const auto comma = list.find(',');
    const auto item = list.substr(0, comma);
    Id value{};
    const auto end = item.data() + item.size();
    const auto parsed = std::from_chars(item.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < minimum || value > maximum) {
      throw std::invalid_argument("Invalid partition ID list");
    }
    ids.push_back(value);
    if (comma == std::string_view::npos) {
      return ids;
    }
    list.remove_prefix(comma + 1);
  }
}

} // namespace simx

#endif
