#include <cstdint>
#include <iostream>
#include <limits>
#include <utility>
#include "evently/domain.hpp"

int main() {
  using Limits = std::numeric_limits<std::int64_t>;
  const std::pair<std::int64_t, bool> cases[] = {
      {Limits::min(), false}, {-2, false}, {-1, false}, {0, false}, {1, true},
      {2, true}, {99, true}, {50000, true}, {99999, true}, {100000, true},
      {100001, false}, {100002, false}, {Limits::max(), false}};
  int failures = 0;
  for (const auto& [capacity, expected] : cases) {
    bool accepted = true;
    try {
      evently::TicketSpec{"普通票", "入场凭证", capacity}.validate();
    } catch (const evently::Error& error) {
      if (error.code() != "INVALID_CAPACITY") throw;
      accepted = false;
    }
    std::cout << capacity << " expected=" << expected << " actual=" << accepted << '\n';
    failures += accepted != expected;
  }
  return failures == 0 ? 0 : 1;
}
