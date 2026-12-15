#include "ryx/ryx.hpp"

#include "check.hpp"
#include "start_awaiting.hpp"

#include <expected>
#include <optional>
#include <utility>

namespace {

struct Probe
{
  int& moves;

  explicit Probe(int& count)
      : moves(count)
  {
  }
  Probe(const Probe&) = delete;
  Probe(Probe&& other) noexcept
      : moves(other.moves)
  {
    ++moves;
  }

  std::expected<int, int> operator()() const
  {
    return 1;
  }
  std::expected<int, int> operator()(int value) const
  {
    return value + 1;
  }
};

void constructs_chain_stages_directly()
{
  int moves = 0;
  auto chain =
      ryx::run<"A">(Probe(moves)).next<"B">(Probe(moves)).next<"C">(Probe(moves));
  check(moves == 6);
  auto named = std::move(chain).msg<"last">();
  check(moves == 9);
  const decltype(named)::Outcome result = std::move(named);
  check(result && *result == 3);
}

void constructs_materialized_cause_once()
{
  int moves = 0;
  auto chain = ryx::run<"Failed">(
      [&] { return std::expected<int, Probe>(std::unexpect, moves); });
  const decltype(chain)::Outcome result = std::move(chain);
  check(!result && moves == 1);
  check(&check_alternative<ryx::Failure<"Failed", Probe>>(result.error())
             .cause.moves == &moves);
}

std::expected<int, int> _seed()
{
  return 40;
}
std::expected<int, int> _increment(int value)
{
  return value + 1;
}
ryx::task<std::expected<int, int>> _async_increment(int value)
{
  co_return value + 1;
}

void binds_functions_without_storing_addresses()
{
  auto chain = ryx::run<"A", _seed>().next<"B", _increment>();
  using Dynamic = decltype(ryx::run<"A">(_seed).next<"B">(_increment));
  static_assert(sizeof(chain) <= sizeof(Dynamic));
  const decltype(chain)::Outcome result = std::move(chain);
  check(result && *result == 41);

  auto async =
      ryx::run<"A", _seed>().next<"B", _async_increment>().next<"C", _increment>();
  std::optional<decltype(async)::Outcome> output;
  const auto driver = capture_awaited(std::move(async), output);
  check(driver.done() && output && static_cast<bool>(*output) && **output == 42);
}

void constructs_match_callable_once()
{
  int moves = 0;
  Probe callback(moves);
  const auto result = ryx::run<"A">(_seed).match(
      std::move(callback), ryx::on<"A">([](const auto& fault) {
        return std::expected<int, int>(std::unexpect, fault.cause);
      }));
  check(result && *result == 41 && moves == 1);
}

} // namespace

int main()
{
  constructs_chain_stages_directly();
  constructs_materialized_cause_once();
  binds_functions_without_storing_addresses();
  constructs_match_callable_once();
}
