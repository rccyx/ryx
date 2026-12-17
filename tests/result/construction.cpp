#include "ryx/result.hpp"

#include "check.hpp"

#include <any>
#include <concepts>
#include <expected>
#include <system_error>
#include <utility>

namespace {

using Code = std::errc;
using ryx::err;
using ryx::ok;
using ryx::Result;

static_assert(!std::convertible_to<decltype(ok()), Result<std::any, Code>>);
static_assert(!std::convertible_to<decltype(ok(nullptr)), Result<void, Code>>);
static_assert(!std::convertible_to<decltype(err(0)), Result<int, Code>>);
static_assert(std::convertible_to<decltype(err(Code{})), Result<Code, Code>>);
static_assert(
    std::same_as<decltype(std::declval<Result<int, Code>&>().value()), int&>);
static_assert(
    std::same_as<decltype(std::declval<Result<int, Code>>().value()), int&&>);

void unwraps_payload_before_type_erasure()
{
  const Result<std::any, Code> erased = ok(42);
  check(erased && std::any_cast<int>(&*erased) != nullptr);
}

void same_payload_and_cause_types_keep_distinct_branches()
{
  const Result<Code, Code> success = ok(Code::invalid_argument);
  const Result<Code, Code> failure = err(Code::invalid_argument);
  check(success && *success == Code::invalid_argument);
  check(!failure && failure.error() == Code::invalid_argument);
}

struct Transfers
{
  int copies = 0;
  int moves = 0;
};

struct Probe
{
  Transfers& transfers;

  explicit Probe(Transfers& counts)
      : transfers(counts)
  {
  }
  Probe(const Probe& other)
      : transfers(other.transfers)
  {
    ++transfers.copies;
  }
  Probe(Probe&& other) noexcept
      : transfers(other.transfers)
  {
    ++transfers.moves;
  }
};

void constructs_wrapped_values_and_errors_once()
{
  Transfers success;
  auto value = ok(Probe(success));
  success = {};
  const Result<Probe, Code> copied = value;
  check(copied && success.copies == 1 && success.moves == 0);
  success = {};
  const Result<Probe, Code> moved = std::move(value);
  check(moved && success.copies == 0 && success.moves == 1);

  Transfers failure;
  auto cause = err(Probe(failure));
  failure = {};
  const Result<int, Probe> copied_error = cause;
  check(!copied_error && failure.copies == 1 && failure.moves == 0);
  failure = {};
  const Result<int, Probe> moved_error = std::move(cause);
  check(!moved_error && failure.copies == 0 && failure.moves == 1);
}

struct Immovable
{
  int value;
  explicit Immovable(int first, int second)
      : value(first + second)
  {
  }
  Immovable(const Immovable&) = delete;
  Immovable(Immovable&&) = delete;
};

void constructs_immovable_payload_and_error_in_place()
{
  const Result<Immovable, Code> value(std::in_place, 20, 22);
  const Result<int, Immovable> failure(std::unexpect, 20, 22);
  check(value && value->value == 42);
  check(!failure && failure.error().value == 42);
}

} // namespace

int main()
{
  unwraps_payload_before_type_erasure();
  same_payload_and_cause_types_keep_distinct_branches();
  constructs_wrapped_values_and_errors_once();
  constructs_immovable_payload_and_error_in_place();
}
