#include "ryx/ryx.hpp"

#include "check.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>

namespace {

using Code = std::errc;
using ryx::err;
using ryx::ok;
using ryx::Result;

void void_stage_passes_no_argument_and_failure_stops_chain()
{
  using Failure = ryx::Failure<"NullFailed", std::unique_ptr<int>>;
  bool published = false;
  auto plan = ryx::run<"VoidFailed">([]() -> Result<void, Code> { return ok(); })
                  .next<"NullFailed">([]() -> Result<void, std::unique_ptr<int>> {
                    return err(std::make_unique<int>(42));
                  })
                  .next<"PublishFailed">([&]() -> Result<void, Code> {
                    published = true;
                    return ok();
                  });
  using Outcome =
      Result<void, std::variant<ryx::Failure<"VoidFailed", Code>, Failure,
                                ryx::Failure<"PublishFailed", Code>>>;
  static_assert(std::same_as<typename decltype(plan)::Outcome, Outcome>);
  const Outcome outcome(std::move(plan));
  check(!outcome && !published);
  check(*check_alternative<Failure>(outcome.error()).cause == 42);
}

ryx::task<Result<void, Code>> _ready()
{
  co_return ok();
}

StartedCoroutine resumes_sync_stage_without_a_void_argument()
{
  auto pending = ryx::run<"ReadyFailed">(_ready).next<"ReadFailed">(
      []() -> std::expected<int, Code> { return 42; });
  using Outcome = Result<int, std::variant<ryx::Failure<"ReadyFailed", Code>,
                                           ryx::Failure<"ReadFailed", Code>>>;
  static_assert(decltype(pending)::ASYNC);
  const auto outcome = co_await std::move(pending);
  static_assert(std::same_as<decltype(outcome), const Outcome>);
  check(outcome && *outcome == 42);
}

enum class FetchError
{
  unavailable
};

ryx::task<std::expected<void, FetchError>> _offline()
{
  co_return std::unexpected(FetchError::unavailable);
}

StartedCoroutine awaits_async_void_failure()
{
  const auto outcome = co_await ryx::run<"Offline">(_offline).ctx("fetching");
  check(!outcome);
  const auto& error = check_alternative<
      ryx::Failure<"Offline", FetchError, "", std::tuple<std::string>>>(
      outcome.error());
  check(error.cause == FetchError::unavailable);
  check(error.ctx == std::tuple{"fetching"});
}

StartedCoroutine matches_async_void_success()
{
  const auto stage = []() -> ryx::task<std::expected<void, bool>> {
    co_return std::expected<void, bool>{};
  };
  bool matched = false;
  bool failed = false;
  co_await ryx::run<"VoidFailed">(stage).match(
      [&] { matched = true; },
      ryx::on<"VoidFailed">([&](auto&) { failed = true; }));
  check(matched && !failed);
}

StartedCoroutine matches_move_only_terminal_output()
{
  auto value = std::make_unique<int>(42);
  const auto outcome = co_await ryx::run<"ReadyFailed">(_ready).match(
      [&]() -> std::unique_ptr<int>&& { return std::move(value); },
      ryx::on<"ReadyFailed">([](auto&) { return std::make_unique<int>(0); }));
  check(!value && outcome && *outcome == 42);

  const auto failed = co_await ryx::run<"Offline">(_offline).match(
      [] { return std::make_unique<int>(0); }, ryx::on<"Offline">([](auto& fault) {
        check(fault.cause == FetchError::unavailable);
        return std::make_unique<int>(42);
      }));
  check(failed && *failed == 42);
}

} // namespace

int main()
{
  void_stage_passes_no_argument_and_failure_stops_chain();
  check(resumes_sync_stage_without_a_void_argument().done());
  check(awaits_async_void_failure().done());
  check(matches_async_void_success().done());
  check(matches_move_only_terminal_output().done());
}
