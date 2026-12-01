#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t COUNT = 4096;

template <class Plan> auto _frames(Plan plan, std::size_t count)
{
  auto framed = std::move(plan).ctx("0");
  for (std::size_t i = 1; i < count; ++i) {
    auto text = std::to_string(i);
    framed = std::move(framed).ctx(text);
    text.clear();
  }
  return framed;
}

void _unbounded_owned_context_keeps_order()
{
  auto plan = _frames(ryx::run<"Failed">([]() -> std::expected<int, int> {
                        return std::unexpected(42);
                      }),
                      COUNT)
                  .msg<"Failure">()
                  .next<"Skipped">(
                      [](int value) { return std::expected<int, int>{value}; })
                  .ctx("last");
  const ryx::Result outcome = std::move(plan);
  check(!outcome);
  using Fault = ryx::Failure<"Failed", int, "Failure">;
  const auto& failure = check_alternative<Fault>(outcome.error());
  check(failure.cause == 42 && failure.ctx.size() == COUNT + 1);
  for (std::size_t i = 0; i < COUNT; ++i) {
    check(failure.ctx[i] == std::to_string(i));
  }
  check(failure.ctx.back() == "last");
}

ryx::task<std::expected<void, int>> _fail(ManualEvent& event)
{
  co_await event;
  co_return std::unexpected(42);
}

auto _child(ManualEvent& event)
{
  return ryx::run<"Child">([] { return std::expected<void, int>{}; }).next([&] {
    return _frames(ryx::run<"Failed">(std::bind_front(_fail, std::ref(event))),
                   COUNT);
  });
}

StartedCoroutine _await_nested(ManualEvent& event,
                               std::vector<std::string>& observed)
{
  auto plan = ryx::run<"Parent">([] { return std::expected<void, int>{}; })
                  .ctx("outer")
                  .ctx("")
                  .next([&] { return _child(event); });
  auto outcome = co_await std::move(plan);
  check(!outcome);
  observed = std::move(std::get<ryx::Failure<"Failed", int>>(outcome.error()).ctx);
}

void _nested_context_crosses_contextless_chains()
{
  ManualEvent event;
  std::vector<std::string> observed;
  const auto run = _await_nested(event, observed);
  check(event.has_waiter() && observed.empty());
  event.signal();
  check(run.done() && observed.size() == COUNT + 2);
  check(observed[0] == "outer" && observed[1].empty());
  for (std::size_t i = 0; i < COUNT; ++i) {
    check(observed[i + 2] == std::to_string(i));
  }
}

void _context_from_successful_child_does_not_leak()
{
  const ryx::Result outcome =
      ryx::run<"Parent">([] { return std::expected<void, int>{}; })
          .ctx("parent")
          .next([] {
            return _frames(
                ryx::run<"Child">([] { return std::expected<void, int>{}; }),
                COUNT);
          })
          .next<"Failed">(
              []() -> std::expected<void, int> { return std::unexpected(42); })
          .ctx("suffix");
  check(!outcome);
  const auto& fault =
      check_alternative<ryx::Failure<"Failed", int>>(outcome.error());
  check(fault.ctx == std::vector<std::string>{"parent", "suffix"});
}

void _context_owns_text_after_the_source_changes()
{
  std::string text = "original";
  auto plan =
      ryx::run<"QueryFailed">([]() -> std::expected<void, std::unique_ptr<int>> {
        return std::unexpected(std::make_unique<int>(42));
      }).ctx(text);
  text = "changed";
  ryx::Result outcome = std::move(plan);
  static_assert(std::same_as<decltype(outcome), decltype(plan)::Outcome>);
  check(!outcome);
  const auto& failure =
      check_alternative<ryx::Failure<"QueryFailed", std::unique_ptr<int>>>(
          outcome.error());
  check(*failure.cause == 42);
  check(failure.ctx == std::vector<std::string>{"original"});
}

void _empty_context_is_preserved_during_promotion()
{
  std::string text = "second";
  auto plan = ryx::run<"Failed">(
                  []() -> std::expected<void, int> { return std::unexpected(42); })
                  .ctx("")
                  .ctx(text);
  text.clear();
  const ryx::Result outcome = std::move(plan);
  check(!outcome);
  const auto& failure =
      check_alternative<ryx::Failure<"Failed", int>>(outcome.error());
  check(failure.ctx == std::vector<std::string>{"", "second"});
}

StartedCoroutine _contextless_root_enters_contextful_child(ManualEvent& event)
{
  const auto outcome =
      co_await ryx::run<"Parent">([] { return std::expected<void, int>{}; })
          .next([&] {
            return ryx::run<"Child">([&] { return _fail(event); }).ctx("child");
          })
          .next<"Skipped">([] { return std::expected<void, int>{}; });
  check(!outcome);
  const auto& failure =
      check_alternative<ryx::Failure<"Child", int>>(outcome.error());
  check(failure.ctx == std::vector<std::string>{"child"});
}

void _async_child_has_own_context()
{
  ManualEvent event;
  const auto run = _contextless_root_enters_contextful_child(event);
  check(event.has_waiter());
  event.signal();
  check(run.done());
}

} // namespace

int main()
{
  _context_owns_text_after_the_source_changes();
  _empty_context_is_preserved_during_promotion();
  _async_child_has_own_context();
  _unbounded_owned_context_keeps_order();
  _nested_context_crosses_contextless_chains();
  _context_from_successful_child_does_not_leak();
}
