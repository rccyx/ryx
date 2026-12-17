#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

using Error = std::unique_ptr<int>;
using Fault = ryx::Failure<"ReadFailed", Error, "Unable to read",
                           std::tuple<std::string, std::string>>;

ryx::task<std::expected<int, Error>> _read(ManualEvent& event)
{
  co_await event;
  co_return std::unexpected(std::make_unique<int>(42));
}

auto _nested(ManualEvent& event, bool& published)
{
  return ryx::run<"OpenFailed">([] { return std::expected<void, int>{}; })
      .msg<"Unable to open">()
      .next([&] {
        return ryx::run<"ReadFailed">([&] { return _read(event); })
            .msg<"Unable to read">()
            .ctx("child");
      })
      .next<"PublishFailed">([&](int) -> std::expected<void, int> {
        published = true;
        return {};
      })
      .msg<"Unable to publish">()
      .ctx("parent");
}

ryx::task<std::string_view> _report(ManualEvent& event, const Fault& fault)
{
  co_await event;
  check(*fault.cause == 42);
  check(fault.ctx == std::tuple{"parent", "child"});
  co_return Fault::msg();
}

auto _match_nested(ManualEvent& read, ManualEvent& report, bool& published)
{
  return _nested(read, published)
      .match([] { return std::string_view{}; },
             ryx::on<"OpenFailed">([](auto&) { return std::string_view{}; }),
             ryx::on<"ReadFailed">(
                 [&](const Fault& fault) { return _report(report, fault); }),
             ryx::on<"PublishFailed">([](auto&) { return std::string_view{}; }));
}

void nested_async_msg_outlives_the_chain()
{
  ManualEvent read;
  ManualEvent report;
  std::string_view observed;
  bool published = false;
  {
    const auto run =
        capture_awaited(_match_nested(read, report, published), observed);
    check(read.has_waiter() && !report.has_waiter() && observed.empty());
    read.signal();
    check(report.has_waiter() && observed.empty());
    report.signal();
    check(run.done());
  }
  check(observed == "Unable to read" && !published);
}

StartedCoroutine _await_nested(ManualEvent& read, std::string_view& observed,
                               bool& published)
{
  auto plan = _nested(read, published);
  using Outcome = decltype(plan)::Outcome;
  static_assert(std::convertible_to<decltype(plan), ryx::task<Outcome>>);
  static_assert(!std::convertible_to<decltype(plan), Outcome>);
  ryx::task<Outcome> pending = std::move(plan);
  check(!read.has_waiter());
  const auto outcome = co_await std::move(pending);
  check(!outcome);
  check(*check_alternative<Fault>(outcome.error()).cause == 42);
  observed = Fault::msg();
}

void async_conversion_retains_msg()
{
  ManualEvent read;
  std::string_view observed;
  bool published = false;
  const auto run = _await_nested(read, observed, published);
  check(read.has_waiter() && observed.empty());
  read.signal();
  check(run.done() && observed == "Unable to read" && !published);
}

} // namespace

int main()
{
  nested_async_msg_outlives_the_chain();
  async_conversion_retains_msg();
}
