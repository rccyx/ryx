#include "ryx/ryx.hpp"

#include "chain_callbacks.hpp"

int main()
{
  using namespace compile_case;

#if defined(DUPLICATE_MSG)
  static_cast<void>(
      ryx::run<"First">(READ).msg<"one">().ctx("scope").msg<"two">());
#elif defined(EMPTY_MSG)
  static_cast<void>(ryx::run<"First">(READ).msg<"">());
#elif defined(NESTED_MSG)
  static_cast<void>(ryx::run<"First">(READ)
                        .next([&](int&) { return ryx::run<"Child">(READ); })
                        .msg<"invalid">());
#else
#  error "select a rejection case"
#endif
}
