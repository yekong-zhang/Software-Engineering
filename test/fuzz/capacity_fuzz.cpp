#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include "capacity.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* bytes, std::size_t size) {
  if (size != sizeof(std::int64_t)) return 0;
  std::int64_t capacity;
  std::memcpy(&capacity, bytes, sizeof(capacity));
  bool expected = true;
  if (capacity < 1) expected = false;
  if (capacity > 100000) expected = false;
  if (evently::validCapacity(capacity) != expected) std::abort();
  return 0;
}
