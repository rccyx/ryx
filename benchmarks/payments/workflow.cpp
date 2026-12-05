#include "workflow.hpp"

#include "ryx/ryx.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <cstdlib>
#include <utility>
#include <variant>

namespace bench {

namespace {

template <ryx::FixedString Tag> using Fault = ryx::Failure<Tag, OrderError>;
using TaggedError = std::variant<Fault<"ParseFailed">, Fault<"ValidationFailed">,
                                 Fault<"PricingFailed">, Fault<"AuthorizationFailed">>;
using TaggedReceipt = std::expected<std::uint32_t, TaggedError>;

template <ryx::FixedString Tag> auto _fault(OrderError cause)
{
  return std::unexpected(TaggedError(Fault<Tag>{.cause = cause, .ctx = {}}));
}

std::expected<Quote, TaggedError> _prepare_tagged(Request request)
{
  const auto parsed = parse(request);
  if (!parsed) {
    return _fault<"ParseFailed">(parsed.error());
  }
  const auto validated = validate(*parsed);
  if (!validated) {
    return _fault<"ValidationFailed">(validated.error());
  }
  auto quoted = price(*validated);
  if (!quoted) {
    return _fault<"PricingFailed">(quoted.error());
  }
  return *quoted;
}

TaggedReceipt _tag_authorization(Receipt receipt)
{
  if (!receipt) {
    return _fault<"AuthorizationFailed">(receipt.error());
  }
  return *receipt;
}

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

ryx::task<Receipt> _native_async(Request request)
{
  const auto quote = parse(request).and_then(validate).and_then(price);
  if (!quote) {
    co_return std::unexpected(quote.error());
  }
  co_return co_await authorize_async(*quote);
}

ryx::task<TaggedReceipt> _manual_tagged_async(Request request)
{
  auto quote = _prepare_tagged(request);
  if (!quote) {
    co_return std::unexpected(std::move(quote).error());
  }
  co_return _tag_authorization(co_await authorize_async(*quote));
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

Receipt native(Request request)
{
  return parse(request).and_then(validate).and_then(price).and_then(authorize);
}

Receipt manual_tagged(Request request)
{
  auto quote = _prepare_tagged(request);
  if (!quote) {
    return _inspect(TaggedReceipt(std::unexpect, std::move(quote).error()));
  }
  return _inspect(_tag_authorization(authorize(*quote)));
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

Receipt native_async(Request request)
{
  return _wait(_native_async(request));
}

Receipt manual_tagged_async(Request request)
{
  return _wait(_manual_tagged_async(request));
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
