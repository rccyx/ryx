#include "ryx/ryx.hpp"

#include "check.hpp"
#include "start_awaiting.hpp"

#include <expected>
#include <string_view>
#include <type_traits>

namespace {

template <bool Async> auto _step(int stage, int fail)
{
  auto call = [=](int value) -> std::expected<int, int> {
    if (fail == stage) {
      return std::unexpected(stage);
    }
    return value + 1;
  };
  if constexpr (Async) {
    return [call](int value) -> ryx::task<std::expected<int, int>> {
      co_return call(value);
    };
  }
  else {
    return call;
  }
}

template <bool Async> auto _pipeline(int fail)
{
  return ryx::run<"First">([fail] { return _step<false>(0, fail)(0); })
      .template msg<"first">()
      .template next<"Second">(_step<Async>(1, fail))
      .template next<"Third">(_step<false>(2, fail))
      .template msg<"third">();
}

struct Observation
{
  int value;
  std::string_view tag;
  std::string_view msg;

  bool operator==(const Observation&) const = default;
};

template <bool Async> auto _observe(int fail)
{
  auto report = [](const auto& fault) {
    using StageFault = std::remove_cvref_t<decltype(fault)>;
    return Observation{.value = fault.cause,
                       .tag = StageFault::tag(),
                       .msg = StageFault::msg()};
  };
  return _pipeline<Async>(fail).match(
      [](int value) { return Observation{.value = value, .tag = {}, .msg = {}}; },
      ryx::on<"Third">(report), ryx::on<"First">(report),
      ryx::on<"Second">(report));
}

void _each_stage_has_its_own_optional_msg()
{
  const Observation expected[] = {
      {.value = 3, .tag = {},       .msg = {}     },
      {.value = 0, .tag = "First",  .msg = "first"},
      {.value = 1, .tag = "Second", .msg = {}     },
      {.value = 2, .tag = "Third",  .msg = "third"}
  };
  for (int fail = -1; fail < 3; ++fail) {
    const auto& wanted = expected[fail + 1];
    check(_observe<false>(fail) == wanted);
    Observation observed{};
    check(capture_awaited(_observe<true>(fail), observed).done());
    check(observed == wanted);
  }
}

} // namespace

int main()
{
  _each_stage_has_its_own_optional_msg();
}
