#ifndef RYX_BENCH_DRIVER_HPP
#define RYX_BENCH_DRIVER_HPP

#include "started_coroutine.hpp"
#include "workflows.hpp"

#include <cstdlib>
#include <utility>

namespace bench {

template <bool Materialize, class Pending>
StartedCoroutine _complete(Pending pending, Word& output)
{
  if constexpr (Materialize) {
    const auto outcome = co_await std::move(pending);
    output = inspect(outcome);
  }
  else {
    output = co_await std::move(pending);
  }
}

template <bool Materialize = false, class Pending> Word _wait(Pending pending)
{
  Word output = 0;
  const auto run = _complete<Materialize>(std::move(pending), output);
  if (!run.done()) {
    std::abort();
  }
  return output;
}

template <int N, Mode M, bool Nested = false, int Context = 0,
          bool Materialize = false, bool Messages = false>
Word ryx_workflow(Word seed, int fail)
{
  auto plan = context<Context>(chain<N, M, Nested, Messages>(seed, fail));
  if constexpr (Materialize && M == Mode::sync) {
    return inspect(typename decltype(plan)::Outcome(std::move(plan)));
  }
  else if constexpr (Materialize) {
    return _wait<true>(std::move(plan));
  }
  else {
    auto pending = matched(std::move(plan), std::make_index_sequence<N>{});
    if constexpr (M == Mode::sync) {
      return pending;
    }
    else {
      return _wait(std::move(pending));
    }
  }
}

template <int N, Mode M> Word manual_workflow(Word seed, int fail)
{
  if constexpr (M == Mode::sync) {
    return manual_sync<N>(seed, fail);
  }
  else {
    return _wait(manual_async<N, M>(seed, fail));
  }
}

template <Mode M> Word manual_unrolled_workflow(Word seed, int fail)
{
  return _wait(manual_unrolled_async<M>(seed, fail));
}

} // namespace bench

#endif // RYX_BENCH_DRIVER_HPP
