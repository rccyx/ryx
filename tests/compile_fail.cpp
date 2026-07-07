#include "ryx/ryx.hpp"

#include <expected>

// cmake selects one invalid program per compiler invocation

int main()
{
  const auto stage = [] {
    return std::expected<int, bool>(42);
  };
  const auto next = [](int& value) {
    return std::expected<int, bool>(value);
  };
  const auto success = [](int& value) {
    return value;
  };
  const auto fail = [](auto&) {
    return 0;
  };

#if defined(MISSING_ARM)
  return ryx::step<"First">(stage).and_then<"Second">(next).match(
      success, ryx::on<"First">(fail));
#elif defined(UNKNOWN_ARM)
  return ryx::step<"First">(stage).match(success, ryx::on<"Other">(fail));
#elif defined(DUPLICATE_ARM)
  return ryx::step<"First">(stage).and_then<"Second">(next).match(
      success, ryx::on<"First">(fail), ryx::on<"First">(fail));
#elif defined(DUPLICATE_TAG)
  static_cast<void>(ryx::step<"First">(stage).and_then<"First">(next).resolve());
#elif defined(WRONG_RETURN)
  return ryx::step<"First">(stage).match(
      success, ryx::on<"First">([](auto&) { return false; }));
#elif defined(WRONG_ASYNC_RETURN)
  auto pending = ryx::step<"First">(stage).match(
      success,
      ryx::on<"First">([](auto&) -> ryx::task<bool> { co_return false; }));
  (void)pending;
#elif defined(MISSING_CHILD_ARM)
  return ryx::step<"First">(stage)
      .and_then([&](int&) { return ryx::step<"Child">(stage); })
      .match(success, ryx::on<"First">(fail));
#elif defined(DUPLICATE_CHILD_TAG)
  static_cast<void>(ryx::step<"First">(stage)
                        .and_then([&](int&) { return ryx::step<"First">(stage); })
                        .resolve());
#elif defined(VOID_STAGE_ARITY)
  static_cast<void>(ryx::step<"First">([] { return std::expected<void, bool>{}; })
                        .and_then<"Second">(next)
                        .resolve());
#elif defined(VOID_MATCH_ARITY)
  return ryx::step<"First">([] { return std::expected<void, bool>{}; })
      .match(success, ryx::on<"First">(fail));
#elif defined(VALUE_STAGE_ARITY)
  static_cast<void>(ryx::step<"First">(stage).and_then<"Second">(stage).resolve());
#elif defined(WRONG_ERROR_TYPE)
  return ryx::step<"First">(stage).match(
      success,
      ryx::on<"First">([](const ryx::Failure<"First", int>&) { return 0; }));
#endif
}
