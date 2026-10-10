#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <cstdlib>
#include <expected>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace {

using Code = std::errc;
template <ryx::FixedString Tag> using Fault = ryx::Failure<Tag, Code>;
using OrderOutcome =
    ryx::Result<int,
                std::variant<Fault<"OrderFailed">, Fault<"ReadQuantityFailed">,
                             Fault<"AdjustFailed">, Fault<"QuoteFailed">,
                             Fault<"PriceFailed">, Fault<"PublishFailed">>>;

struct Order
{
  std::optional<OrderOutcome> outcome;
  std::optional<int> published;
};

auto _normalize(int quantity)
{
  return ryx::run<"ReadQuantityFailed">([quantity]() -> std::expected<int, Code> {
           if (quantity == 0) {
             return std::unexpected(Code::invalid_argument);
           }
           return quantity;
         })
      .and_then<"AdjustFailed">(
          [](int value) -> ryx::Result<int, Code> { return ryx::ok(value + 1); })
      .ctx("normalizing quantity");
}

ryx::task<ryx::Result<int, Code>> _price(int quantity)
{
  if (quantity < 0) {
    co_return ryx::err(Code::result_out_of_range);
  }
  co_return ryx::ok(quantity * 10);
}

auto _quote(int quantity)
{
  return ryx::run<"QuoteFailed">(
             [quantity]() -> ryx::Result<int, Code> { return ryx::ok(quantity); })
      .and_then([](int value) {
        return ryx::run<"PriceFailed">([value] { return _price(value); })
            .ctx("pricing items");
      })
      .ctx("building quote");
}

Run _place_order(int quantity, Order& order)
{
  int started = 0;
  auto prefix =
      ryx::run<"OrderFailed">([quantity, &started]() -> ryx::Result<int, Code> {
        ++started;
        return ryx::ok(quantity);
      }).and_then(_normalize);
  check(started == 0);

  auto quoted = std::move(prefix).and_then(_quote);
  check(started == 0);

  auto pending = std::move(quoted)
                     .and_then([&order](int total) {
                       return ryx::run<"PublishFailed">(
                           [&order, total]() -> ryx::Result<int, Code> {
                             order.published = total;
                             return ryx::ok(total);
                           });
                     })
                     .ctx("placing order");
  check(started == 0);
  static_assert(decltype(pending)::ASYNC);
  static_assert(std::same_as<decltype(pending)::Outcome, OrderOutcome>);
  auto outcome = co_await std::move(pending);
  static_assert(std::same_as<decltype(outcome), OrderOutcome>);
  check(started == 1);
  order.outcome.emplace(std::move(outcome));
}

template <ryx::FixedString Tag>
const Fault<Tag>& _order_failure(const Order& order)
{
  if (!order.outcome) {
    std::abort();
  }
  check(!*order.outcome);
  return check_alternative<Fault<Tag>>(order.outcome->error());
}

void _composes_sibling_and_nested_chains()
{
  Order order;
  check(_place_order(3, order).done());
  check(order.outcome && *order.outcome && **order.outcome == 40);
  check(order.published == 40);
}

void _failure_skips_later_children_and_keeps_context()
{
  Order early;
  check(_place_order(0, early).done());
  const auto& quantity = _order_failure<"ReadQuantityFailed">(early);
  check(quantity.cause == Code::invalid_argument);
  check(quantity.ctx ==
        std::vector<std::string>{"placing order", "normalizing quantity"});
  check(!early.published);

  Order late;
  check(_place_order(-2, late).done());
  const auto& price = _order_failure<"PriceFailed">(late);
  check(price.cause == Code::result_out_of_range);
  check(price.ctx == std::vector<std::string>{"placing order", "building quote",
                                              "pricing items"});
  check(!late.published);
}

} // namespace

int main()
{
  _composes_sibling_and_nested_chains();
  _failure_skips_later_children_and_keeps_context();
}
