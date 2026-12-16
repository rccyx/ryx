#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "resume_awaited.hpp"
#include "start_awaiting.hpp"

#include <concepts>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

constexpr std::string_view HELD_TEXT = "value held across terminal suspension";

ryx::task<std::size_t> _read_after_signal(ManualEvent& event,
                                          std::string_view text)
{
  co_await event;
  check(text == HELD_TEXT);
  co_return text.size();
}

void awaits_async_success_before_releasing_values()
{
  ManualEvent event;
  auto pending =
      ryx::run<"ReadFailed">([]() -> ryx::task<std::expected<std::string, bool>> {
        co_return std::string(HELD_TEXT);
      })
          .match(
              [&](const std::string& text) {
                return _read_after_signal(event, text);
              },
              ryx::on<"ReadFailed">([](auto&) { return std::size_t{0}; }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(resume_awaited<std::size_t>(event, std::move(pending)) ==
        HELD_TEXT.size());
}

void async_failure_handler_promotes_sync_chain_and_owns_cause()
{
  ManualEvent event;
  auto pending = ryx::run<"ReadFailed">([]() -> std::expected<int, std::string> {
                   return std::unexpected(std::string(HELD_TEXT));
                 })
                     .match([](int&) { return std::size_t{0}; },
                            ryx::on<"ReadFailed">([&](const auto& failure) {
                              return _read_after_signal(event, failure.cause);
                            }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(resume_awaited<std::size_t>(event, std::move(pending)) ==
        HELD_TEXT.size());
}

using Error = std::unique_ptr<int>;
using Failure = ryx::Failure<"QueryFailed", Error, "",
                             std::tuple<std::string, std::string, std::string>>;

ryx::task<std::expected<void, Error>> _query(ManualEvent& event)
{
  co_await event;
  co_return std::unexpected(std::make_unique<int>(42));
}

ryx::task<int> _report(ManualEvent& event, Failure& failure)
{
  co_await event;
  check(failure.ctx == std::tuple{"outer", "inner", "query"});
  co_return *failure.cause;
}

auto _read_query(ManualEvent& query)
{
  return ryx::run<"ReadFailed">([] { return std::expected<void, int>{}; })
      .next([&] {
        return ryx::run<"QueryFailed">([&] { return _query(query); })
            .ctx<"query">();
      })
      .ctx("inner");
}

auto _nested_query(ManualEvent& query, ManualEvent& report, bool& published)
{
  return ryx::run<"OpenFailed">([] { return std::expected<void, int>{}; })
      .next([&] { return _read_query(query); })
      .next([&published] {
        published = true;
        return ryx::run<"PublishFailed">(
            [] { return std::expected<void, int>{}; });
      })
      .ctx<"outer">()
      .match([] { return 0; }, ryx::on<"OpenFailed">([](auto&) { return -1; }),
             ryx::on<"ReadFailed">([](auto&) { return -2; }),
             ryx::on<"QueryFailed">(
                 [&](Failure& failure) { return _report(report, failure); }),
             ryx::on<"PublishFailed">([](auto&) { return -3; }));
}

void nested_failure_skips_suffix_and_owns_async_handler_context()
{
  ManualEvent query;
  ManualEvent report;
  bool published = false;
  auto pending = _nested_query(query, report, published);
  check(!query.has_waiter() && !report.has_waiter());
  std::optional<int> output;
  const auto run = capture_awaited(std::move(pending), output);
  check(query.has_waiter() && !report.has_waiter() && !output);
  query.signal();
  check(!query.has_waiter() && report.has_waiter() && !output);
  report.signal();
  check(run.done() && output == 42 && !published);
}

void cancels_suspended_error_handler()
{
  ManualEvent query;
  ManualEvent report;
  std::optional<int> output;
  bool published = false;
  {
    const auto run =
        capture_awaited(_nested_query(query, report, published), output);
    query.signal();
    check(!run.done() && report.has_waiter() && !output);
  }
  check(!query.has_waiter() && !report.has_waiter() && !output && !published);
}

} // namespace

int main()
{
  awaits_async_success_before_releasing_values();
  async_failure_handler_promotes_sync_chain_and_owns_cause();
  nested_failure_skips_suffix_and_owns_async_handler_context();
  cancels_suspended_error_handler();
}
