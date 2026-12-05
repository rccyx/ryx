#include "ryx/ryx.hpp"

#include "chain_callbacks.hpp"

#include <expected>

int main()
{
  using namespace compile_case;

#if defined(WRONG_RETURN)
  return ryx::run<"First">(READ).match(
      VALUE, ryx::on<"First">([](auto&) { return false; }));
#elif defined(WRONG_ASYNC_RETURN)
  auto pending = ryx::run<"First">(READ).match(
      VALUE, ryx::on<"First">([](auto&) -> ryx::task<bool> { co_return false; }));
  (void)pending;
#elif defined(VOID_STAGE_ARITY)
  static_cast<void>(ryx::run<"First">([] {
                      return std::expected<void, bool>{};
                    }).next<"Second">(FORWARD));
#elif defined(VOID_MATCH_ARITY)
  return ryx::run<"First">([] { return std::expected<void, bool>{}; })
      .match(VALUE, ryx::on<"First">(FALLBACK));
#elif defined(VALUE_STAGE_ARITY)
  static_cast<void>(ryx::run<"First">(READ).next<"Second">(READ));
#elif defined(WRONG_ERROR_TYPE)
  return ryx::run<"First">(READ).match(
      VALUE,
      ryx::on<"First">([](const ryx::Failure<"First", int>&) { return 0; }));
#elif defined(WRONG_MSG_TYPE)
  return ryx::run<"First">(READ).msg<"one">().match(
      VALUE,
      ryx::on<"First">([](const ryx::Failure<"First", bool>&) { return 0; }));
#elif defined(WRONG_CONTEXT_TYPE)
  return ryx::run<"First">(READ).ctx(42).match(
      VALUE,
      ryx::on<"First">([](const ryx::Failure<"First", bool>&) { return 0; }));
#else
#  error "select a rejection case"
#endif
}
