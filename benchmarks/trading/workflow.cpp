#include "workflow.hpp"

#include "ryx/ryx.hpp"

#include <variant>

namespace bench::trading {

namespace {

auto _runner(Request request)
{
  return ryx::run<"DecodeFailed">([request] { return decode(request.packet); })
      .next<"ValidateFailed">([&limits = request.limits](Quote quote) {
        return validate(quote, limits);
      })
      .next<"UpdateFailed">([&book = request.book](Quote quote) {
        return update(book, quote);
      })
      .next<"RiskRejected">([&limits = request.limits](const Quote& quote) {
        return decide(quote, limits);
      });
}

} // namespace

Outcome manual(Request request)
{
  const auto decoded = decode(request.packet);
  if (!decoded) {
    return std::unexpected(decoded.error());
  }

  const auto validated = validate(*decoded, request.limits);
  if (!validated) {
    return std::unexpected(validated.error());
  }

  const auto updated = update(request.book, *validated);
  if (!updated) {
    return std::unexpected(updated.error());
  }

  return decide(*updated, request.limits);
}

Outcome match(Request request)
{
  const auto failure = [](const auto& fault) -> Outcome {
    return std::unexpected(fault.cause);
  };
  return _runner(request).match(
      [](const Decision& decision) -> Outcome { return decision; },
      ryx::on<"DecodeFailed">(failure), ryx::on<"ValidateFailed">(failure),
      ryx::on<"UpdateFailed">(failure), ryx::on<"RiskRejected">(failure));
}

Outcome materialized(Request request)
{
  ryx::Result outcome = _runner(request);
  if (outcome) {
    return *outcome;
  }
  return std::visit(
      [](const auto& failure) -> Outcome {
        return std::unexpected(failure.cause);
      },
      outcome.error());
}

} // namespace bench::trading
