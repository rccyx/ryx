#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "resume_awaited.hpp"
#include "start_awaiting.hpp"

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

ryx::task<std::expected<std::string_view, bool>> _fetch(ManualEvent& event,
                                                        const std::string& owned)
{
  co_await event;
  co_return std::string_view(owned);
}

auto _borrow_from_parent(ManualEvent& event)
{
  return ryx::run<"OpenFailed">(
             [] { return std::expected<std::string, bool>("connection"); })
      .next([&](std::string& owned) {
        return ryx::run<"FetchFailed">([&] { return _fetch(event, owned); });
      })
      .next<"ParseFailed">([](std::string_view& text) {
        check(text == "connection");
        return std::expected<std::size_t, bool>(text.size());
      });
}

void _promotes_async_child_and_keeps_parent_storage_alive()
{
  ManualEvent event;
  auto pending = _borrow_from_parent(event).match(
      [](std::size_t& size) { return size; },
      ryx::on<"OpenFailed">([](auto&) { return std::size_t{0}; }),
      ryx::on<"FetchFailed">([](auto&) { return std::size_t{0}; }),
      ryx::on<"ParseFailed">([](auto&) { return std::size_t{0}; }));

  check(resume_awaited<std::size_t>(event, std::move(pending)) == 10);
}

void _direct_await_keeps_intermediate_storage_alive()
{
  ManualEvent event{};
  auto chain = _borrow_from_parent(event);
  check(!event.has_waiter());
  std::optional<decltype(chain)::Outcome> output;
  const auto run = capture_awaited(chain, output);
  check(event.has_waiter());
  check(!output);
  event.signal();
  check(run.done());
  check(output && *output && **output == 10);
}

} // namespace

int main()
{
  _promotes_async_child_and_keeps_parent_storage_alive();
  _direct_await_keeps_intermediate_storage_alive();
}
