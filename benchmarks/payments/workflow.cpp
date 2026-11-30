#include "workflow.hpp"

#include "ryx/ryx.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <cstdlib>
#include <utility>
#include <variant>

namespace bench {

namespace {

std::expected<Quote, OrderError> _prepare_manual(Request request)
{
  const auto parsed = parse(request);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }
  const auto validated = validate(*parsed);
  if (!validated) {
    return std::unexpected(validated.error());
  }
  return price(*validated);
}

auto _prepare_ryx(Request request)
{
  return ryx::run<"ParseFailed">([request] { return parse(request); })
      .next<"ValidationFailed">(validate)
      .next<"PricingFailed">(price);
}

template <class Chain> auto _match(Chain chain)
{
  const auto success = [](std::uint32_t cents) -> Receipt { return cents; };
  const auto failure = [](const auto& fault) -> Receipt {
    return std::unexpected(fault.cause);
  };

  return std::move(chain).match(
      success, ryx::on<"ParseFailed">(failure),
      ryx::on<"ValidationFailed">(failure), ryx::on<"PricingFailed">(failure),
      ryx::on<"AuthorizationFailed">(failure));
}

template <class Outcome> Receipt _inspect(const Outcome& outcome)
{
  if (outcome) {
    return *outcome;
  }
  return std::visit(
      [](const auto& failure) -> Receipt {
        return std::unexpected(failure.cause);
      },
      outcome.error());
}

ryx::task<Receipt> _manual_async(Request request)
{
  const auto quote = _prepare_manual(request);
  if (!quote) {
    co_return std::unexpected(quote.error());
  }
  co_return co_await authorize_async(*quote);
}

ryx::task<Receipt> _manual_delayed(DelayedRequest request)
{
  const auto quote = _prepare_manual(request.order);
  if (!quote) {
    co_return std::unexpected(quote.error());
  }
  co_return co_await authorize_after(*quote, request.delay);
}

auto _delayed_plan(DelayedRequest request)
{
  return _prepare_ryx(request.order).next<"AuthorizationFailed">(
      [delay = request.delay](const Quote& quote) {
        return authorize_after(quote, delay);
      });
}

template <class Pending> StartedCoroutine _complete(Pending pending, Receipt& receipt)
{
  auto outcome = co_await std::move(pending);
  if constexpr (std::same_as<decltype(outcome), Receipt>) {
    receipt = outcome;
  }
  else {
    receipt = _inspect(outcome);
  }
}

template <class Pending> Receipt _wait(Pending pending)
{
  Receipt receipt{};
  const auto driver = _complete(std::move(pending), receipt);
  // authorization completes on the calling thread, even during a simulated wait.
  if (!driver.done()) {
    std::abort();
  }
  return receipt;
}

} // namespace

Receipt manual(Request request)
{
  const auto quote = _prepare_manual(request);
  if (!quote) {
    return std::unexpected(quote.error());
  }
  return authorize(*quote);
}

Receipt match(Request request)
{
  return _match(_prepare_ryx(request).next<"AuthorizationFailed">(authorize));
}

Receipt materialized(Request request)
{
  ryx::Result outcome =
      _prepare_ryx(request).next<"AuthorizationFailed">(authorize);
  return _inspect(outcome);
}

Receipt manual_async(Request request)
{
  return _wait(_manual_async(request));
}

Receipt match_async(Request request)
{
  return _wait(
      _match(_prepare_ryx(request).next<"AuthorizationFailed">(authorize_async)));
}

Receipt materialized_async(Request request)
{
  return _wait(_prepare_ryx(request).next<"AuthorizationFailed">(authorize_async));
}

Receipt manual_delayed(DelayedRequest request)
{
  return _wait(_manual_delayed(request));
}

Receipt match_delayed(DelayedRequest request)
{
  return _wait(_match(_delayed_plan(request)));
}

Receipt materialized_delayed(DelayedRequest request)
{
  return _wait(_delayed_plan(request));
}

} // namespace bench
