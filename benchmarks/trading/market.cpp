#include "market.hpp"

#include <algorithm>

namespace bench::trading {

namespace {

void _write_word(std::span<std::byte, 4> bytes, std::uint32_t value)
{
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    bytes[i] = static_cast<std::byte>((value >> (i * 8)) & 0xffU);
  }
}

std::uint32_t _read_word(std::span<const std::byte, 4> bytes)
{
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    value |= std::to_integer<std::uint32_t>(bytes[i]) << (i * 8);
  }
  return value;
}

} // namespace

Packet encode(const Quote& quote)
{
  Packet packet{};
  const std::span bytes(packet);
  _write_word(bytes.subspan<0, 4>(), quote.sequence);
  _write_word(bytes.subspan<4, 4>(), quote.symbol);
  _write_word(bytes.subspan<8, 4>(), quote.bid);
  _write_word(bytes.subspan<12, 4>(), quote.ask);
  _write_word(bytes.subspan<16, 4>(), quote.bid_size);
  _write_word(bytes.subspan<20, 4>(), quote.ask_size);
  return packet;
}

std::expected<Quote, TradeError> decode(std::span<const std::byte> packet)
{
  if (packet.size() != Packet{}.size()) {
    return std::unexpected(TradeError::malformed_packet);
  }
  return Quote{
      _read_word(packet.subspan<0, 4>()),
      _read_word(packet.subspan<4, 4>()),
      _read_word(packet.subspan<8, 4>()),
      _read_word(packet.subspan<12, 4>()),
      _read_word(packet.subspan<16, 4>()),
      _read_word(packet.subspan<20, 4>()),
  };
}

std::expected<Quote, TradeError> validate(Quote quote, const Limits& limits)
{
  if (quote.symbol != limits.symbol) {
    return std::unexpected(TradeError::invalid_instrument);
  }
  if (quote.bid == 0 || quote.bid >= quote.ask ||
      quote.bid_size == 0 || quote.ask_size == 0) {
    return std::unexpected(TradeError::invalid_quote);
  }
  return quote;
}

std::expected<Quote, TradeError> update(Book& book, Quote quote)
{
  if (quote.sequence <= book.top.sequence) {
    return std::unexpected(TradeError::stale_sequence);
  }
  book.top = quote;
  return book.top;
}

Outcome decide(const Quote& quote, const Limits& limits)
{
  if (quote.ask > limits.buy_limit) {
    return Decision{};
  }

  const auto quantity = std::min(quote.ask_size, limits.desired_quantity);
  const auto notional = std::uint64_t{quote.ask} * quantity;
  if (quantity == 0 || quantity > limits.max_quantity ||
      notional > limits.max_notional) {
    return std::unexpected(TradeError::risk_limit);
  }

  return Decision{Order{
      .sequence = quote.sequence,
      .symbol = quote.symbol,
      .price = quote.ask,
      .quantity = quantity,
  }};
}

} // namespace bench::trading
