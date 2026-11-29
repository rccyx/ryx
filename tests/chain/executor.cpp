#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <cstdlib>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

using Error = std::unique_ptr<int>;
using Failure = ryx::Failure<"QueryFailed", Error>;

ryx::task<std::expected<void, Error>> _query(Event& event)
{
  co_await event;
  co_return std::unexpected(std::make_unique<int>(42));
}

ryx::task<int> _report(Event& event, Failure& failure)
{
  co_await event;
  check(failure.ctx == std::vector<std::string>{"outer", "inner", "query"});
  co_return *failure.cause;
}

Run _wait(ryx::task<int> pending, std::optional<int>& output)
{
  output = co_await std::move(pending);
  co_return;
}

auto _read_query(Event& query)
{
  return ryx::run<"ReadFailed">([] { return std::expected<void, int>{}; })
      .next([&] {
        return ryx::run<"QueryFailed">([&] { return _query(query); }).ctx("query");
      })
      .ctx("inner");
}

auto _nested_query(Event& query, Event& report)
{
  return ryx::run<"OpenFailed">([] { return std::expected<void, int>{}; })
      .next([&] { return _read_query(query); })
      .next([] {
        std::abort();
        return ryx::run<"PublishFailed">(
            [] { return std::expected<void, int>{}; });
      })
      .ctx("outer")
      .match([] { return 0; }, ryx::on<"OpenFailed">([](auto&) { return -1; }),
             ryx::on<"ReadFailed">([](auto&) { return -2; }),
             ryx::on<"QueryFailed">(
                 [&](Failure& failure) { return _report(report, failure); }),
             ryx::on<"PublishFailed">([](auto&) { return -3; }));
}

void _nested_failure_skips_suffix_and_owns_async_handler_context()
{
  Event query;
  Event report;
  auto pending = _nested_query(query, report);
  check(!query.waiting && !report.waiting);
  std::optional<int> output;
  const auto run = _wait(std::move(pending), output);
  check(query.waiting && !report.waiting && !output);
  query.signal();
  check(!query.waiting && report.waiting && !output);
  report.signal();
  check(run.done() && output == 42);
}

void _cancels_suspended_error_handler()
{
  Event query;
  Event report;
  std::optional<int> output;
  {
    const auto run = _wait(_nested_query(query, report), output);
    query.signal();
    check(!run.done() && report.waiting && !output);
  }
  check(!query.waiting && !report.waiting && !output);
}

void _result_materializes_typed_failure_and_owned_text()
{
  std::string text = "original";
  auto plan = ryx::run<"QueryFailed">([]() -> std::expected<void, Error> {
                return std::unexpected(std::make_unique<int>(42));
              }).ctx(text);
  text = "changed";
  ryx::Result outcome = std::move(plan);
  static_assert(std::same_as<decltype(outcome), decltype(plan)::Outcome>);
  check(!outcome);
  const auto& failure = check_alternative<Failure>(outcome.error());
  check(*failure.cause == 42);
  check(failure.ctx == std::vector<std::string>{"original"});
}

Run _result_async(Event& event, std::optional<int>& output)
{
  auto plan = ryx::run<"QueryFailed">([&] { return _query(event); });
  ryx::task<decltype(plan)::Outcome> pending = std::move(plan);
  static_assert(
      std::same_as<decltype(pending), ryx::task<decltype(plan)::Outcome>>);
  check(!event.waiting);
  const auto outcome = co_await std::move(pending);
  check(!outcome);
  output = *check_alternative<Failure>(outcome.error()).cause;
}

void _result_async_is_lazy()
{
  Event event;
  std::optional<int> output;
  const auto run = _result_async(event, output);
  check(event.waiting && !output);
  event.signal();
  check(run.done() && output == 42);
}

} // namespace

int main()
{
  _nested_failure_skips_suffix_and_owns_async_handler_context();
  _cancels_suspended_error_handler();
  _result_materializes_typed_failure_and_owned_text();
  _result_async_is_lazy();
}
