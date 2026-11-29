#include "ryx/ryx.hpp"

#include "chain_callbacks.hpp"

int main()
{
  using namespace compile_case;

#if defined(MISSING_ARM)
  return ryx::run<"First">(READ).next<"Second">(FORWARD).match(
      VALUE, ryx::on<"First">(FALLBACK));
#elif defined(UNKNOWN_ARM)
  return ryx::run<"First">(READ).match(VALUE, ryx::on<"Other">(FALLBACK));
#elif defined(DUPLICATE_ARM)
  return ryx::run<"First">(READ).next<"Second">(FORWARD).match(
      VALUE, ryx::on<"First">(FALLBACK), ryx::on<"First">(FALLBACK));
#elif defined(MISSING_CHILD_ARM)
  return ryx::run<"First">(READ)
      .next([&](int&) { return ryx::run<"Child">(READ); })
      .match(VALUE, ryx::on<"First">(FALLBACK));
#else
#  error "select a rejection case"
#endif
}
