#include "workflow.hpp"

#include "ryx/ryx.hpp"

#include <variant>

namespace bench::trading {

namespace {

template <ryx::FixedString Tag> using Fault = ryx::Failure<Tag, TradeError>;
using TaggedError = std::variant<Fault<"DecodeFailed">, Fault<"ValidateFailed">,
                                 Fault<"UpdateFailed">, Fault<"RiskRejected">>;
using TaggedOutcome = std::expected<Decision, TaggedError>;

template <ryx::FixedString Tag> auto _fault(TradeError cause)
{
  return std::unexpected(TaggedError(Fault<Tag>{.cause = cause, .ctx = {}}));
}

TaggedOutcome _manual_tagged(Request request)
{
  const auto decoded = decode(request.packet);
  if (!decoded) {
    return _fault<"DecodeFailed">(decoded.error());
  }
  const auto validated = validate(*decoded, request.limits);
  if (!validated) {
    return _fault<"ValidateFailed">(validated.error());
  }
  const auto updated = update(request.book, *validated);
  if (!updated) {
    return _fault<"UpdateFailed">(updated.error());
  }
  auto decision = decide(*updated, request.limits);
  if (!decision) {
    return _fault<"RiskRejected">(decision.error());
  }
  return *decision;
}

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

Outcome native(Request request)
{
  return decode(request.packet)
      .and_then([&](const Quote& quote) { return validate(quote, request.limits); })
      .and_then([&](const Quote& quote) { return update(request.book, quote); })
      .and_then([&](const Quote& quote) { return decide(quote, request.limits); });
}

Outcome manual_tagged(Request request)
{
  const auto outcome = _manual_tagged(request);
  if (outcome) {
    return *outcome;
  }
  return std::visit([](const auto& fault) -> Outcome {
    return std::unexpected(fault.cause);
  }, outcome.error());
}

} // namespace bench::trading
