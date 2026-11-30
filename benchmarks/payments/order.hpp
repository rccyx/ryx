#ifndef RYX_BENCH_ORDER_HPP
#define RYX_BENCH_ORDER_HPP

#include "ryx/task.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <string_view>

namespace bench {

enum class OrderError
{
  invalid_quantity,
  invalid_price,
  quantity_out_of_range,
  zero_price,
  amount_overflow,
  insufficient_credit
};

struct Request
{
  std::string_view quantity;
  std::string_view price_cents;
  std::uint32_t credit_cents;
};

struct Order
{
  std::uint32_t quantity;
  std::uint32_t price_cents;
  std::uint32_t credit_cents;
};

struct Quote
{
  std::uint32_t total_cents;
  std::uint32_t credit_cents;
};

using Receipt = std::expected<std::uint32_t, OrderError>;

std::expected<Order, OrderError> parse(Request request);
std::expected<Order, OrderError> validate(const Order& order);
std::expected<Quote, OrderError> price(const Order& order);
Receipt authorize(const Quote& quote);
ryx::task<Receipt> authorize_async(Quote quote);
ryx::task<Receipt> authorize_after(Quote quote, std::chrono::milliseconds delay);

} // namespace bench

#endif // RYX_BENCH_ORDER_HPP
