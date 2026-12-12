#include "capacity.hpp"
#include <cassert>
extern long long nondet_longlong();
int main() {
  const auto n = nondet_longlong();
  // Outside either limit the ticket must be rejected.
  const bool expected = !(n < 1 || n > 100000);
  assert(evently::validCapacity(n) == expected);
}
