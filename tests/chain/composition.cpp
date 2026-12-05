#include "ryx/ryx.hpp"

#include "check.hpp"
#include "started_coroutine.hpp"

#include <concepts>
#include <expected>
#include <optional>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

using Code = std::errc;
template <ryx::FixedString Tag, class Context = std::tuple<std::string>>
using Fault = ryx::Failure<Tag, Code, "", Context>;
using OrderOutcome = ryx::Result<
    int,
    std::variant<
        Fault<"OrderFailed">,
        Fault<"ReadQuantityFailed", std::tuple<std::string, std::string>>,
        Fault<"AdjustFailed", std::tuple<std::string, std::string>>,
        Fault<"QuoteFailed", std::tuple<std::string, std::string>>,
        Fault<"PriceFailed", std::tuple<std::string, std::string, std::string>>,
        Fault<"PublishFailed">>>;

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
      .next<"AdjustFailed">(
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
      .next([](int value) {
        return ryx::run<"PriceFailed">([value] { return _price(value); })
            .ctx("pricing items");
      })
      .ctx("building quote");
}

StartedCoroutine _place_order(int quantity, Order& order)
{
  int started = 0;
  auto prefix =
      ryx::run<"OrderFailed">([quantity, &started]() -> ryx::Result<int, Code> {
        ++started;
        return ryx::ok(quantity);
      }).next(_normalize);
  check(started == 0);

  auto quoted = std::move(prefix).next(_quote);
  check(started == 0);

  auto pending = std::move(quoted)
                     .next([&order](int total) {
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

template <ryx::FixedString Tag, class Context>
const Fault<Tag, Context>& _order_failure(const Order& order)
{
  if (!order.outcome) {
    fail_check();
  }
  check(!*order.outcome);
  return check_alternative<Fault<Tag, Context>>(order.outcome->error());
}

void composes_sibling_and_nested_chains()
{
  Order order;
  check(_place_order(3, order).done());
  check(order.outcome && *order.outcome && **order.outcome == 40);
  check(order.published == 40);
}

void failure_skips_later_children_and_keeps_context()
{
  Order early;
  check(_place_order(0, early).done());
  const auto& quantity =
      _order_failure<"ReadQuantityFailed", std::tuple<std::string, std::string>>(
          early);
  check(quantity.cause == Code::invalid_argument);
  check(quantity.ctx == std::tuple{"placing order", "normalizing quantity"});
  check(!early.published);

  Order late;
  check(_place_order(-2, late).done());
  const auto& price =
      _order_failure<"PriceFailed",
                     std::tuple<std::string, std::string, std::string>>(late);
  check(price.cause == Code::result_out_of_range);
  check(price.ctx ==
        std::tuple{"placing order", "building quote", "pricing items"});
  check(!late.published);
}

} // namespace

int main()
{
  composes_sibling_and_nested_chains();
  failure_skips_later_children_and_keeps_context();
}
