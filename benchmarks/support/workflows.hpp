#ifndef RYX_BENCH_WORKFLOWS_HPP
#define RYX_BENCH_WORKFLOWS_HPP

#include "ryx/ryx.hpp"

#include "operations.hpp"

#include <cstddef>
#include <utility>
#include <variant>

namespace bench {
enum class Mode
{
  sync,
  first,
  middle,
  last,
  all
};

struct Position
{
  int stages;
  int index;
};

constexpr bool is_async(Mode mode, Position position)
{
  const auto [stages, index] = position;
  return mode == Mode::all || (mode == Mode::first && index == 0) ||
         (mode == Mode::middle && index == stages / 2) ||
         (mode == Mode::last && index == stages - 1);
}

template <int N, Mode M> constexpr bool is_async(int index)
{
  return is_async(M, {.stages = N, .index = index});
}

template <int I> consteval auto tag()
{
  static_assert(I >= 0 && I < 100);
  char text[] = "Step00";
  text[4] = static_cast<char>('0' + I / 10);
  text[5] = static_cast<char>('0' + I % 10);
  return ryx::FixedString{text};
}

template <int I, int N, Mode M> auto operation(int fail)
{
  return [fail](Word value) {
    const Step input{.value = value, .index = I, .fail = fail};
    if constexpr (is_async<N, M>(I)) {
      return async_step(input);
    }
    else {
      return step(input);
    }
  };
}

template <int I, int End, int N, Mode M, class Chain>
auto append(Chain chain, int fail)
{
  if constexpr (I == End) {
    return chain;
  }
  else {
    return append<I + 1, End, N, M>(
        std::move(chain).template and_then<tag<I>()>(operation<I, N, M>(fail)),
        fail);
  }
}

template <int Start, int End, int N, Mode M> auto segment(Word seed, int fail)
{
  return append<Start + 1, End, N, M>(ryx::run<tag<Start>()>([seed, fail] {
                                        return operation<Start, N, M>(fail)(seed);
                                      }),
                                      fail);
}

template <int N, Mode M, bool Nested = false> auto chain(Word seed, int fail)
{
  if constexpr (Nested) {
    static_assert(N >= 2);
    return segment<0, N / 2, N, M>(seed, fail).and_then([fail](Word value) {
      return segment<N / 2, N, N, M>(value, fail);
    });
  }
  else {
    return segment<0, N, N, M>(seed, fail);
  }
}

template <class Chain, std::size_t... I>
auto matched(Chain chain, std::index_sequence<I...>)
{
  const auto error = [](const auto& fault) {
    return failure_code(fault.cause, fault.ctx.size());
  };
  return std::move(chain).match([](Word value) { return value; },
                                ryx::on<tag<static_cast<int>(I)>()>(error)...);
}

template <class Outcome> Word inspect(const Outcome& outcome)
{
  if (outcome) {
    return *outcome;
  }
  return std::visit(
      [](const auto& fault) {
        return failure_code(fault.cause, fault.ctx.size());
      },
      outcome.error());
}

template <int N> Word manual_sync(Word seed, int fail)
{
  for (int i = 0; i < N; ++i) {
    const auto outcome = step({.value = seed, .index = i, .fail = fail});
    if (!outcome) {
      return failure_code(outcome.error(), 0);
    }
    seed = *outcome;
  }
  return seed;
}

template <int N, int I = 0> Word manual_unrolled(Word seed, int fail)
{
  if constexpr (I == N) {
    return seed;
  }
  else {
    const auto outcome = step({.value = seed, .index = I, .fail = fail});
    if (!outcome) {
      return failure_code(outcome.error(), 0);
    }
    return manual_unrolled<N, I + 1>(*outcome, fail);
  }
}

template <int N, Mode M> ryx::task<Word> manual_async(Word seed, int fail)
{
  for (int i = 0; i < N; ++i) {
    const Step input{.value = seed, .index = i, .fail = fail};
    const auto outcome =
        is_async<N, M>(i) ? co_await async_step(input) : step(input);
    if (!outcome) {
      co_return failure_code(outcome.error(), 0);
    }
    seed = *outcome;
  }
  co_return seed;
}

template <int Count, class Chain> auto context(Chain chain)
{
  if constexpr (Count == 0) {
    return chain;
  }
  else {
    return context<Count - 1>(
        std::move(chain).ctx("long diagnostic message owned by the chain"));
  }
}
} // namespace bench
#endif
