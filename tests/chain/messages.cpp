#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <cstdlib>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using Error = std::unique_ptr<int>;
using Fault = ryx::Failure<"ReadFailed", Error, "Unable to read">;

static_assert(Fault::tag() == "ReadFailed");
static_assert(Fault::msg() == "Unable to read");
static_assert(ryx::Failure<"ReadFailed", Error>::msg().empty());
static_assert(sizeof(Fault) == sizeof(ryx::Failure<"ReadFailed", Error>));
static_assert(alignof(Fault) == alignof(ryx::Failure<"ReadFailed", Error>));

template <class T>
concept HasResult = requires(T&& plan) { std::move(plan).result(); };

template <class T>
concept HasAndThen = requires(T&& plan) {
  std::move(plan).template and_then<"Removed">(
      [](int x) { return std::expected<int, int>{x}; });
};

void _msg_preserves_layout_and_lazy_execution()
{
  const auto read = [] {
    return std::expected<int, int>{42};
  };
  using Plain = decltype(ryx::run<"ReadFailed">(read));
  using Described = decltype(ryx::run<"ReadFailed">(read).msg<"Unable to read">());
  static_assert(sizeof(Plain) == sizeof(Described));
  static_assert(alignof(Plain) == alignof(Described));
  static_assert(std::convertible_to<Described, Described::Outcome>);
  static_assert(!HasResult<Plain> && !HasAndThen<Plain>);

  auto plan =
      ryx::run<"ReadFailed">([cause = std::make_unique<int>(
                                  42)]() mutable -> std::expected<int, Error> {
        return std::unexpected(std::move(cause));
      })
          .ctx("before")
          .msg<"Unable to read">()
          .ctx("after");
  const ryx::Result outcome = std::move(plan);
  static_assert(std::same_as<decltype(outcome), const decltype(plan)::Outcome>);
  check(!outcome);
  const auto& failure = check_alternative<Fault>(outcome.error());
  check(*failure.cause == 42);
  check(failure.ctx == std::vector<std::string>{"before", "after"});
}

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

Run _observe_async(int fail, Observation& observed)
{
  observed = co_await _observe<true>(fail);
  co_return;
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
    check(_observe_async(fail, observed).done());
    check(observed == wanted);
  }
}

ryx::task<std::expected<int, Error>> _read(Event& event)
{
  co_await event;
  co_return std::unexpected(std::make_unique<int>(42));
}

auto _nested(Event& event)
{
  return ryx::run<"OpenFailed">([] { return std::expected<void, int>{}; })
      .msg<"Unable to open">()
      .next([&] {
        return ryx::run<"ReadFailed">([&] { return _read(event); })
            .msg<"Unable to read">()
            .ctx("child");
      })
      .next<"PublishFailed">([](int) -> std::expected<void, int> { std::abort(); })
      .msg<"Unable to publish">()
      .ctx("parent");
}

ryx::task<std::string_view> _report(Event& event, const Fault& fault)
{
  co_await event;
  check(*fault.cause == 42);
  check(fault.ctx == std::vector<std::string>{"parent", "child"});
  co_return Fault::msg();
}

Run _match_nested(Event& read, Event& report, std::string_view& observed)
{
  observed = co_await _nested(read).match(
      [] { return std::string_view{}; },
      ryx::on<"OpenFailed">([](auto&) { return std::string_view{}; }),
      ryx::on<"ReadFailed">(
          [&](const Fault& fault) { return _report(report, fault); }),
      ryx::on<"PublishFailed">([](auto&) { return std::string_view{}; }));
  co_return;
}

void _nested_async_msg_outlives_the_chain()
{
  Event read;
  Event report;
  std::string_view observed;
  {
    const auto run = _match_nested(read, report, observed);
    check(read.waiting && !report.waiting && observed.empty());
    read.signal();
    check(report.waiting && observed.empty());
    report.signal();
    check(run.done());
  }
  check(observed == "Unable to read");
}

Run _await_nested(Event& read, std::string_view& observed)
{
  auto plan = _nested(read);
  using Outcome = decltype(plan)::Outcome;
  static_assert(std::convertible_to<decltype(plan), ryx::task<Outcome>>);
  static_assert(!std::convertible_to<decltype(plan), Outcome>);
  ryx::task<Outcome> pending = std::move(plan);
  check(!read.waiting);
  const auto outcome = co_await std::move(pending);
  check(!outcome);
  check(*check_alternative<Fault>(outcome.error()).cause == 42);
  observed = Fault::msg();
}

void _async_conversion_retains_msg()
{
  Event read;
  std::string_view observed;
  const auto run = _await_nested(read, observed);
  check(read.waiting && observed.empty());
  read.signal();
  check(run.done() && observed == "Unable to read");
}

} // namespace

int main()
{
  _msg_preserves_layout_and_lazy_execution();
  _each_stage_has_its_own_optional_msg();
  _nested_async_msg_outlives_the_chain();
  _async_conversion_retains_msg();
}
