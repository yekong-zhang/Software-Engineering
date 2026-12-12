#pragma once

#include <cstdint>

namespace evently {
constexpr bool validCapacity(std::int64_t capacity) {
  return capacity >= 1 && capacity <= 100000;
}
}  // namespace evently
