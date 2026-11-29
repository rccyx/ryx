#include "ryx/ryx.hpp"

#include "chain_callbacks.hpp"

#include <expected>

int main()
{
  using namespace compile_case;

#if defined(DUPLICATE_TAG)
  static_cast<void>(ryx::run<"First">(READ).next<"First">(FORWARD));
#elif defined(DUPLICATE_CHILD_TAG)
  static_cast<void>(
      ryx::run<"First">(READ).next([&](int&) { return ryx::run<"First">(READ); }));
#elif defined(DUPLICATE_SIBLING_TAG)
  static_cast<void>(ryx::run<"First">(READ)
                        .next([&](int&) { return ryx::run<"Child">(READ); })
                        .next([](int value) {
                          return ryx::run<"Child">(
                              [value] { return std::expected<int, int>(value); });
                        }));
#elif defined(DUPLICATE_DESCRIBED_TAG)
  static_cast<void>(ryx::run<"First">(READ).msg<"one">().next<"First">(FORWARD));
#else
#  error "select a rejection case"
#endif
}
