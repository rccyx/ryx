#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace {

using Code = std::errc;
using Plain = ryx::Failure<"Failed", Code>;
static_assert(sizeof(Plain) == sizeof(Code));
static_assert(std::is_trivially_destructible_v<Plain>);
static_assert(std::same_as<Plain::ContextType, std::tuple<>>);

struct RequestMetadata
{
  std::uint64_t id;
};

struct RetryMetadata
{
  int attempt;
};

void preserves_heterogeneous_owned_values_in_order()
{
  RequestMetadata request{17};
  std::string storage{"original"};
  char text[] = "text";
  int referenced = 41;
  auto owner = std::make_unique<int>(42);
  const auto* address = owner.get();
  const auto source = std::source_location::current();
  const auto code = std::make_error_code(Code::io_error);

  auto plan = ryx::run<"Failed">([]() -> std::expected<void, Code> {
                return std::unexpected(Code::io_error);
              })
                  .ctx(request)
                  .ctx(std::string_view(storage))
                  .ctx(std::exchange(owner, nullptr))
                  .ctx(RetryMetadata{2})
                  .ctx(code)
                  .ctx(source)
                  .ctx(text)
                  .ctx(std::ref(referenced))
                  .ctx(RetryMetadata{3});
  request.id = 0;
  storage.clear();
  text[0] = 'X';
  referenced = 43;

  using Context =
      std::tuple<RequestMetadata, std::string, std::unique_ptr<int>, RetryMetadata,
                 std::error_code, std::source_location, std::string,
                 std::reference_wrapper<int>, RetryMetadata>;
  using Fault = ryx::Failure<"Failed", Code, "", Context>;
  using Outcome = ryx::Result<void, std::variant<Fault>>;
  static_assert(std::same_as<decltype(plan)::Outcome, Outcome>);
  const Outcome result = std::move(plan);
  check(!result);
  const auto& fault = check_alternative<Fault>(result.error());
  check(fault.cause == Code::io_error);
  check(std::get<0>(fault.ctx).id == 17);
  check(std::get<1>(fault.ctx) == "original");
  check(std::get<2>(fault.ctx).get() == address && *std::get<2>(fault.ctx) == 42);
  check(std::get<3>(fault.ctx).attempt == 2);
  check(std::get<4>(fault.ctx) == code);
  check(std::get<5>(fault.ctx).line() == source.line());
  check(std::get<6>(fault.ctx) == "text");
  check(&std::get<7>(fault.ctx).get() == &referenced);
  check(std::get<7>(fault.ctx).get() == referenced && referenced == 43);
  check(std::get<8>(fault.ctx).attempt == 3);
}

void static_context_preserves_order_and_ownership()
{
  auto plan = ryx::run<"Root">([] { return std::expected<int, int>{42}; })
                  .next([](int value) {
                    return ryx::run<"Child">([value] {
                             return std::expected<int, int>(std::unexpect, value);
                           })
                        .ctx<"child">();
                  })
                  .ctx<"root">()
                  .ctx(7)
                  .ctx<"root">()
                  .ctx<"">();
  using Context =
      std::tuple<std::string, int, std::string, std::string, std::string>;
  using Fault = ryx::Failure<"Child", int, "", Context>;
  const ryx::Result result = std::move(plan);
  check(!result);
  const auto& fault = check_alternative<Fault>(result.error());
  check(fault.cause == 42);
  check(fault.ctx == Context{"root", 7, "root", "", "child"});
}

void static_only_context_is_owned_after_suspension()
{
  ManualEvent ready;
  auto pending = ryx::run<"Failed">([&]() -> ryx::task<std::expected<int, int>> {
                   co_await ready;
                   co_return std::unexpected(42);
                 })
                     .ctx<"outer">()
                     .ctx<"inner">()
                     .ctx<"a\0b">();
  using Context = std::tuple<std::string, std::string, std::string>;
  using Fault = ryx::Failure<"Failed", int, "", Context>;
  using Outcome = decltype(pending)::Outcome;
  std::optional<Outcome> observed;
  const auto run = capture_awaited(std::move(pending), observed);
  check(ready.has_waiter() && !observed);
  ready.signal();
  check(run.done());
  if (!observed.has_value()) {
    fail_check();
  }
  const auto& outcome = *observed;
  check(!outcome);
  const auto& fault = check_alternative<Fault>(outcome.error());
  check(fault.cause == 42);
  check(fault.ctx == Context{"outer", "inner", "a"});
}

template <int N> consteval auto _tag()
{
  auto tag = ryx::FixedString{"Level00"};
  tag.text[5] = static_cast<char>('0' + (N / 10));
  tag.text[6] = static_cast<char>('0' + (N % 10));
  return tag;
}

template <int N> struct Level
{
  int depth = N;
};

template <int N> auto _deep()
{
  if constexpr (N == 14) {
    return ryx::run<_tag<N>()>(
               []() -> std::expected<void, int> { return std::unexpected(42); })
        .ctx(Level<N>{});
  }
  else {
    return ryx::run<_tag<N>()>([] { return std::expected<void, int>{}; })
        .next([] { return _deep<N + 1>(); })
        .ctx(Level<N>{});
  }
}

template <std::size_t... I>
void _check_deep([[maybe_unused]] std::index_sequence<I...> indices)
{
  using Context = std::tuple<Level<static_cast<int>(I)>...>;
  using Fault = ryx::Failure<"Level14", int, "", Context>;
  const ryx::Result result = _deep<0>();
  check(!result);
  const auto& fault = check_alternative<Fault>(result.error());
  check(fault.cause == 42);
  check(((std::get<I>(fault.ctx).depth == static_cast<int>(I)) && ...));
}

struct MoveProbe
{
  int* moves;

  explicit MoveProbe(int& count)
      : moves(&count)
  {
  }
  MoveProbe(const MoveProbe&) = delete;
  MoveProbe(MoveProbe&& other) noexcept
      : moves(other.moves)
  {
    ++*moves;
  }
};

void context_materializes_only_on_failure()
{
  int moves = 0;
  auto success = ryx::run<"Ready">([] {
                   return std::expected<int, int>{7};
                 }).ctx(MoveProbe{moves});
  moves = 0;
  check(std::move(success).match(
            [](int value) { return value; },
            ryx::on<"Ready">([](auto&) -> int { fail_check(); })) == 7);
  check(moves == 0);

  auto failure = ryx::run<"Failed">([]() -> std::expected<int, int> {
                   return std::unexpected(9);
                 }).ctx(MoveProbe{moves});
  moves = 0;
  check(std::move(failure).match(
            [](int) -> int { fail_check(); },
            ryx::on<"Failed">([](auto& error) { return error.cause; })) == 9);
  check(moves == 1);
}

using AsyncFault = ryx::Failure<"QueryFailed", Code, "query failed",
                                std::tuple<RequestMetadata, std::unique_ptr<int>>>;

ryx::task<std::expected<void, Code>> _query(ManualEvent& ready)
{
  co_await ready;
  co_return std::unexpected(Code::io_error);
}

ryx::task<int> _report(ManualEvent& ready, const AsyncFault& fault)
{
  co_await ready;
  check(std::get<0>(fault.ctx).id == 17);
  check(*std::get<1>(fault.ctx) == 42);
  check(fault.cause == Code::io_error);
  co_return 42;
}

void retains_typed_context_across_suspended_failure_handler()
{
  ManualEvent query;
  ManualEvent report;
  auto owner = std::make_unique<int>(42);
  auto pending =
      ryx::run<"OpenFailed">([] { return std::expected<void, Code>{}; })
          .next([&query, owner = std::move(owner)]() mutable {
            return ryx::run<"QueryFailed">([&query] { return _query(query); })
                .msg<"query failed">()
                .ctx(std::exchange(owner, nullptr));
          })
          .ctx(RequestMetadata{17})
          .match([] { return 0; }, ryx::on<"OpenFailed">([](auto&) { return -1; }),
                 ryx::on<"QueryFailed">([&](const AsyncFault& fault) {
                   return _report(report, fault);
                 }));
  check(!query.has_waiter() && !report.has_waiter());
  std::optional<int> observed;
  const auto run = capture_awaited(std::move(pending), observed);
  check(query.has_waiter() && !report.has_waiter() && !observed);
  query.signal();
  check(!query.has_waiter() && report.has_waiter() && !observed);
  report.signal();
  check(run.done() && observed == 42);
}

} // namespace

int main()
{
  preserves_heterogeneous_owned_values_in_order();
  static_context_preserves_order_and_ownership();
  static_only_context_is_owned_after_suspension();
  _check_deep(std::make_index_sequence<15>{});
  context_materializes_only_on_failure();
  retains_typed_context_across_suspended_failure_handler();
}
