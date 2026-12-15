#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"

#include <expected>
#include <memory>
#include <optional>
#include <utility>

namespace {

using Error = std::shared_ptr<int>;

ryx::task<int> _report(ManualEvent& event, const Error& error)
{
  co_await event;
  co_return *error;
}

void retains_only_selected_fault(bool first, bool cancel)
{
  ManualEvent event;
  std::weak_ptr<int> retained;
  auto fail = [&] {
    auto cause = std::make_shared<int>(first ? 41 : 42);
    retained = cause;
    return std::expected<int, Error>(std::unexpect, std::move(cause));
  };
  auto chain = ryx::run<"First">([&] {
                 if (first) {
                   return fail();
                 }
                 return std::expected<int, Error>(0);
               }).next<"Second">([&](int) { return fail(); });
  const auto report = [&](const auto& fault) {
    return _report(event, fault.cause);
  };
  auto pending =
      std::move(chain).match([](int value) { return value; },
                             ryx::on<"First">(report), ryx::on<"Second">(report));
  std::optional<int> output;
  {
    const auto driver = capture_awaited(std::move(pending), output);
    check(!driver.done() && event.has_waiter() && !retained.expired());
    if (!cancel) {
      event.signal();
      check(driver.done() && output == (first ? 41 : 42));
    }
  }
  check(!event.has_waiter() && retained.expired());
  check(output.has_value() != cancel);
}

} // namespace

int main()
{
  retains_only_selected_fault(true, false);
  retains_only_selected_fault(false, false);
  retains_only_selected_fault(true, true);
  retains_only_selected_fault(false, true);
}
