#include "ryx/result.hpp"

#include "check.hpp"

#include <any>
#include <concepts>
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

void _unwraps_payload_before_type_erasure()
{
  const Result<std::any, Code> erased = ok(42);
  check(erased && std::any_cast<int>(&*erased) != nullptr);
}

void _same_payload_and_cause_types_keep_distinct_branches()
{
  const Result<Code, Code> success = ok(Code::invalid_argument);
  const Result<Code, Code> failure = err(Code::invalid_argument);
  check(success && *success == Code::invalid_argument);
  check(!failure && failure.error() == Code::invalid_argument);
}

} // namespace

int main()
{
  _unwraps_payload_before_type_erasure();
  _same_payload_and_cause_types_keep_distinct_branches();
}
