#ifndef RYX_BENCH_MARKET_HPP
#define RYX_BENCH_MARKET_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>

namespace bench::trading {

using Packet = std::array<std::byte, 24>;

enum class TradeError
{
  malformed_packet,
  invalid_instrument,
  invalid_quote,
  stale_sequence,
  risk_limit
};

struct Quote
{
  std::uint32_t sequence;
  std::uint32_t symbol;
  std::uint32_t bid;
  std::uint32_t ask;
  std::uint32_t bid_size;
  std::uint32_t ask_size;

  bool operator==(const Quote&) const = default;
};

struct Book
{
  Quote top{};
};

struct Limits
{
  std::uint32_t symbol;
  std::uint32_t buy_limit;
  std::uint32_t desired_quantity;
  std::uint32_t max_quantity;
  std::uint64_t max_notional;
};

struct Order
{
  std::uint32_t sequence;
  std::uint32_t symbol;
  std::uint32_t price;
  std::uint32_t quantity;

  bool operator==(const Order&) const = default;
};

struct Request
{
  std::span<const std::byte> packet;
  Book& book;
  const Limits& limits;
};

using Decision = std::optional<Order>;
using Outcome = std::expected<Decision, TradeError>;

Packet encode(const Quote& quote);
std::expected<Quote, TradeError> decode(std::span<const std::byte> packet);
std::expected<Quote, TradeError> validate(Quote quote, const Limits& limits);
std::expected<Quote, TradeError> update(Book& book, Quote quote);
Outcome decide(const Quote& quote, const Limits& limits);

} // namespace bench::trading

#endif // RYX_BENCH_MARKET_HPP
