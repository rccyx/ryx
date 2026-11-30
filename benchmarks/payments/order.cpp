#include "order.hpp"

#include <charconv>
#include <limits>
#include <system_error>
#include <thread>

namespace bench {

namespace {

std::expected<std::uint32_t, OrderError> _parse_unsigned(
    std::string_view text, OrderError error)
{
  std::uint32_t value = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) {
    return std::unexpected(error);
  }
  return value;
}

} // namespace

std::expected<Order, OrderError> parse(Request request)
{
  const auto quantity = _parse_unsigned(request.quantity, OrderError::invalid_quantity);
  if (!quantity) {
    return std::unexpected(quantity.error());
  }
  const auto unit_price = _parse_unsigned(request.price_cents, OrderError::invalid_price);
  if (!unit_price) {
    return std::unexpected(unit_price.error());
  }
  return Order{*quantity, *unit_price, request.credit_cents};
}

std::expected<Order, OrderError> validate(const Order& order)
{
  if (order.quantity == 0 || order.quantity > 1000) {
    return std::unexpected(OrderError::quantity_out_of_range);
  }
  if (order.price_cents == 0) {
    return std::unexpected(OrderError::zero_price);
  }
  return order;
}

std::expected<Quote, OrderError> price(const Order& order)
{
  const auto gross = std::uint64_t{order.quantity} * order.price_cents;
  const auto discount = order.quantity >= 10 ? gross / 20 : 0;
  const auto total = gross - discount;

  if (total > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(OrderError::amount_overflow);
  }
  return Quote{static_cast<std::uint32_t>(total), order.credit_cents};
}

Receipt authorize(const Quote& quote)
{
  if (quote.total_cents > quote.credit_cents) {
    return std::unexpected(OrderError::insufficient_credit);
  }
  return quote.total_cents;
}

ryx::task<Receipt> authorize_async(Quote quote)
{
  co_return authorize(quote);
}

ryx::task<Receipt> authorize_after(Quote quote, std::chrono::milliseconds delay)
{
  if (delay.count() > 0) {
    std::this_thread::sleep_for(delay);
  }
  co_return authorize(quote);
}

} // namespace bench
