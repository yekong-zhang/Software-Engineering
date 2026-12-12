#pragma once

#include <cstdint>

namespace evently {
constexpr bool validCapacity(std::int64_t capacity) {
  return static_cast<std::uint16_t>(capacity) >= 1 && static_cast<std::uint16_t>(capacity) <= 100000;
}
}  // namespace evently
