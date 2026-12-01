#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"

#include <expected>
#include <optional>

namespace {

enum class Checkpoint
{
  prefix,
  middle,
  suffix,
  complete
};

struct Execution
{
  Checkpoint stop;
  ManualEvent first;
  ManualEvent second;
};

auto _chain(Execution& execution)
{
  return ryx::run<"PrefixFailed">([&]() -> std::expected<void, int> {
           if (execution.stop == Checkpoint::prefix) {
             return std::unexpected(1);
           }
           return {};
         })
      .next<"FirstWait">([&]() -> ryx::task<std::expected<void, int>> {
        co_await execution.first;
        co_return std::expected<void, int>{};
      })
      .next<"MiddleFailed">([&]() -> std::expected<void, int> {
        if (execution.stop == Checkpoint::middle) {
          return std::unexpected(2);
        }
        return {};
      })
      .next<"SecondWait">([&]() -> ryx::task<std::expected<void, int>> {
        co_await execution.second;
        co_return std::expected<void, int>{};
      })
      .next<"SuffixFailed">([&]() -> std::expected<int, int> {
        if (execution.stop == Checkpoint::suffix) {
          return std::unexpected(3);
        }
        return 42;
      });
}

template <class Fault, class Outcome>
void _check_failure(const Outcome& outcome, int cause)
{
  check(!outcome);
  check(check_alternative<Fault>(outcome.error()).cause == cause);
}

void _stops_at_first_failed_segment(Checkpoint stop)
{
  Execution execution{.stop = stop, .first = {}, .second = {}};
  using Outcome = decltype(_chain(execution))::Outcome;
  std::optional<Outcome> outcome;
  const auto run = capture_awaited(_chain(execution), outcome);

  if (stop != Checkpoint::prefix) {
    check(!run.done() && execution.first.has_waiter());
    execution.first.signal();
  }
  if (stop == Checkpoint::suffix || stop == Checkpoint::complete) {
    check(!run.done() && execution.second.has_waiter());
    execution.second.signal();
  }
  check(run.done());
  check(!execution.first.has_waiter() && !execution.second.has_waiter());
  if (!outcome.has_value()) {
    fail_check();
  }
  const auto& completed = *outcome;

  switch (stop) {
    case Checkpoint::prefix:
      _check_failure<ryx::Failure<"PrefixFailed", int>>(completed, 1);
      break;
    case Checkpoint::middle:
      _check_failure<ryx::Failure<"MiddleFailed", int>>(completed, 2);
      break;
    case Checkpoint::suffix:
      _check_failure<ryx::Failure<"SuffixFailed", int>>(completed, 3);
      break;
    case Checkpoint::complete:
      check(completed && *completed == 42);
      break;
  }
}

} // namespace

int main()
{
  _stops_at_first_failed_segment(Checkpoint::prefix);
  _stops_at_first_failed_segment(Checkpoint::middle);
  _stops_at_first_failed_segment(Checkpoint::suffix);
  _stops_at_first_failed_segment(Checkpoint::complete);
}
