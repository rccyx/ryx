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
#include <tuple>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t COUNT = 4096;

template <class Plan> auto _frames(Plan plan, std::size_t count)
{
  std::vector<std::string> frames;
  frames.reserve(count);
  for (std::size_t i = 0; i < count; ++i) {
    frames.emplace_back(std::to_string(i));
  }
  return std::move(plan).ctx(std::move(frames));
}

void unbounded_owned_context_keeps_order()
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
  using Fault = ryx::Failure<"Failed", int, "Failure",
                             std::tuple<std::vector<std::string>, std::string>>;
  const auto& failure = check_alternative<Fault>(outcome.error());
  check(failure.cause == 42 && std::get<0>(failure.ctx).size() == COUNT);
  for (std::size_t i = 0; i < COUNT; ++i) {
    check(std::get<0>(failure.ctx)[i] == std::to_string(i));
  }
  check(std::get<1>(failure.ctx) == "last");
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
  using Fault =
      ryx::Failure<"Failed", int, "",
                   std::tuple<std::string, std::string, std::vector<std::string>>>;
  auto& context = std::get<Fault>(outcome.error()).ctx;
  observed = {std::get<0>(context), std::get<1>(context)};
  for (auto& frame : std::get<2>(context)) {
    observed.push_back(std::move(frame));
  }
}

void nested_context_crosses_contextless_chains()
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

void context_from_successful_child_does_not_leak()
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
  const auto& fault = check_alternative<
      ryx::Failure<"Failed", int, "", std::tuple<std::string, std::string>>>(
      outcome.error());
  check(fault.ctx == std::tuple{"parent", "suffix"});
}

void context_owns_text_after_the_source_changes()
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
      check_alternative<ryx::Failure<"QueryFailed", std::unique_ptr<int>, "",
                                     std::tuple<std::string>>>(outcome.error());
  check(*failure.cause == 42);
  check(failure.ctx == std::tuple{"original"});
}

void inline_text_snapshots_c_arrays_and_preserves_string_types()
{
  char buffer[64];
  buffer[0] = 'x';
  buffer[1] = '\0';
  const char embedded[] = "first\0ignored";
  char long_buffer[80] = "long buffer";
  constexpr char LONG_TEXT[] =
      "a diagnostic longer than the small string optimization";
  auto plan = ryx::run<"Failed">(
                  []() -> std::expected<int, int> { return std::unexpected(42); })
                  .ctx(buffer)
                  .ctx(embedded)
                  .ctx(long_buffer)
                  .ctx(LONG_TEXT);
  buffer[0] = 'y';
  long_buffer[0] = 'X';
  using Fault =
      ryx::Failure<"Failed", int, "",
                   std::tuple<std::string, std::string, std::string, std::string>>;
  const ryx::Result outcome = std::move(plan);
  check(!outcome);
  const auto& fault = check_alternative<Fault>(outcome.error());
  check(fault.ctx == std::tuple{"x", "first", "long buffer", LONG_TEXT});
}

void empty_context_is_preserved_during_promotion()
{
  std::string text = "second";
  auto plan = ryx::run<"Failed">(
                  []() -> std::expected<void, int> { return std::unexpected(42); })
                  .ctx("")
                  .ctx(text);
  text.clear();
  const ryx::Result outcome = std::move(plan);
  check(!outcome);
  const auto& failure = check_alternative<
      ryx::Failure<"Failed", int, "", std::tuple<std::string, std::string>>>(
      outcome.error());
  check(failure.ctx == std::tuple{"", "second"});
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
      check_alternative<ryx::Failure<"Child", int, "", std::tuple<std::string>>>(
          outcome.error());
  check(failure.ctx == std::tuple{"child"});
}

void async_child_has_own_context()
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
  context_owns_text_after_the_source_changes();
  inline_text_snapshots_c_arrays_and_preserves_string_types();
  empty_context_is_preserved_during_promotion();
  async_child_has_own_context();
  unbounded_owned_context_keeps_order();
  nested_context_crosses_contextless_chains();
  context_from_successful_child_does_not_leak();
}
