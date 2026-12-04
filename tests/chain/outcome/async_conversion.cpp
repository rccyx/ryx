#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <optional>
#include <system_error>
#include <utility>
#include <variant>

namespace {

using ReadPortFailure = ryx::Failure<"ReadPortFailed", std::errc>;
using ValidatePortFailure = ryx::Failure<"ValidatePortFailed", std::errc>;
using PortOutcome =
    ryx::Result<int, std::variant<ReadPortFailure, ValidatePortFailure>>;

template <class T>
concept DirectlyAwaitable =
    requires(T&& chain) { std::forward<T>(chain).operator co_await(); };

using Error = std::unique_ptr<int>;
using Failure = ryx::Failure<"QueryFailed", Error>;

ryx::task<std::expected<void, Error>> _query(ManualEvent& event)
{
  co_await event;
  co_return std::unexpected(std::make_unique<int>(42));
}

auto _port_prefix(std::optional<int> port)
{
  return ryx::run<"ReadPortFailed">([port]() -> std::expected<int, std::errc> {
           if (!port) {
             return std::unexpected(std::errc::no_message);
           }
           return *port;
         })
      .next<"ValidatePortFailed">([](int value) -> std::expected<int, std::errc> {
        if (value < 1 || value > 65535) {
          return std::unexpected(std::errc::result_out_of_range);
        }
        return value;
      });
}

void converts_prefix_to_its_typed_result()
{
  auto plan = _port_prefix(8080);
  static_assert(std::same_as<decltype(plan)::Outcome, PortOutcome>);
  static_assert(!DirectlyAwaitable<decltype(plan)>);
  static_assert(std::convertible_to<decltype(plan), PortOutcome>);
  static_assert(!std::constructible_from<PortOutcome, decltype(plan)&>);
  PortOutcome result(std::move(plan));
  static_assert(std::same_as<decltype(result), PortOutcome>);
  check(result && *result == 8080);
}

StartedCoroutine _await_invalid_port(std::optional<int>& published_port)
{
  const auto acknowledge = []() -> ryx::task<std::expected<void, std::errc>> {
    co_return std::expected<void, std::errc>{};
  };
  auto pending = _port_prefix(65536).next<"PublishPortFailed">([&](int port) {
    published_port = port;
    return acknowledge();
  });
  using PublishPortFailure = ryx::Failure<"PublishPortFailed", std::errc>;
  using Outcome =
      ryx::Result<void, std::variant<ReadPortFailure, ValidatePortFailure,
                                     PublishPortFailure>>;
  static_assert(decltype(pending)::ASYNC);
  static_assert(DirectlyAwaitable<decltype(pending)>);
  static_assert(!DirectlyAwaitable<decltype(pending)&>);
  static_assert(!std::constructible_from<Outcome, decltype(pending)>);
  static_assert(std::same_as<decltype(pending)::Outcome, Outcome>);
  const auto result = co_await std::move(pending);
  static_assert(std::same_as<decltype(result), const Outcome>);
  check(!result);
  check(check_alternative<ValidatePortFailure>(result.error()).cause ==
        std::errc::result_out_of_range);
}

void sync_failure_skips_async_suffix()
{
  std::optional<int> published_port;
  check(_await_invalid_port(published_port).done());
  check(!published_port);
}

StartedCoroutine _result_async(ManualEvent& event, std::optional<int>& output)
{
  auto plan = ryx::run<"QueryFailed">([&] { return _query(event); });
  ryx::task<decltype(plan)::Outcome> pending = std::move(plan);
  static_assert(
      std::same_as<decltype(pending), ryx::task<decltype(plan)::Outcome>>);
  check(!event.has_waiter());
  const auto outcome = co_await std::move(pending);
  check(!outcome);
  output = *check_alternative<Failure>(outcome.error()).cause;
}

void converting_to_task_keeps_the_chain_lazy()
{
  ManualEvent event;
  std::optional<int> output;
  const auto run = _result_async(event, output);
  check(event.has_waiter() && !output);
  event.signal();
  check(run.done() && output == 42);
}

} // namespace

int main()
{
  converts_prefix_to_its_typed_result();
  sync_failure_skips_async_suffix();
  converting_to_task_keeps_the_chain_lazy();
}
