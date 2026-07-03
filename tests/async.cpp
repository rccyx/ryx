#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
#  include <stdexcept>
#endif

namespace {

using ReadPortFailure = ryx::Failure<"ReadPortFailed", std::errc>;
using ValidatePortFailure = ryx::Failure<"ValidatePortFailed", std::errc>;
using PortOutcome =
    ryx::Result<int, std::variant<ReadPortFailure, ValidatePortFailure>>;

constexpr std::string_view HELD_TEXT = "value held across terminal suspension";

enum class FetchError
{
  unavailable
};

ryx::task<std::expected<std::string_view, FetchError>>
_fetch(Event& event, const std::string& owned)
{
  co_await event;
  co_return std::string_view(owned);
}

Run _complete(ryx::task<std::size_t> pending, std::optional<std::size_t>& output)
{
  output = co_await std::move(pending);
  co_return;
}

std::size_t _resume_terminal(Event& event, ryx::task<std::size_t> pending)
{
  check(!event.waiting);
  std::optional<std::size_t> output;
  const auto run = _complete(std::move(pending), output);
  check(static_cast<bool>(event.waiting));
  check(!output);
  event.signal();
  check(run.done());
  if (!output) {
    std::abort();
  }
  return *output;
}

void _promotes_async_child_and_keeps_parent_storage_alive()
{
  Event event;
  auto pending =
      ryx::step<"OpenFailed">(
          [] { return std::expected<std::string, bool>("connection"); })
          .and_then([&](std::string& owned) {
            return ryx::step<"FetchFailed">([&] { return _fetch(event, owned); });
          })
          .and_then<"ParseFailed">([](std::string_view& text) {
            check(text == "connection");
            return std::expected<std::size_t, bool>(text.size());
          })
          .match([](std::size_t& size) { return size; },
                 ryx::on<"OpenFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"FetchFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"ParseFailed">([](auto&) { return std::size_t{0}; }));

  check(_resume_terminal(event, std::move(pending)) == 10);
}

ryx::task<std::size_t> _read_after_signal(Event& event, std::string_view text)
{
  co_await event;
  check(text == HELD_TEXT);
  co_return text.size();
}

void _awaits_async_success_before_releasing_values()
{
  Event event;
  auto pending =
      ryx::step<"ReadFailed">([]() -> ryx::task<std::expected<std::string, bool>> {
        co_return std::string(HELD_TEXT);
      })
          .match(
              [&](const std::string& text) {
                return _read_after_signal(event, text);
              },
              ryx::on<"ReadFailed">([](auto&) { return std::size_t{0}; }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(_resume_terminal(event, std::move(pending)) == HELD_TEXT.size());
}

void _async_failure_handler_promotes_sync_chain_and_owns_cause()
{
  Event event;
  auto pending = ryx::step<"ReadFailed">([]() -> std::expected<int, std::string> {
                   return std::unexpected(std::string(HELD_TEXT));
                 })
                     .match([](int&) { return std::size_t{0}; },
                            ryx::on<"ReadFailed">([&](const auto& failure) {
                              return _read_after_signal(event, failure.cause);
                            }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(_resume_terminal(event, std::move(pending)) == HELD_TEXT.size());
}

void _promotes_sync_prefix_with_immovable_value()
{
  auto pending =
      ryx::step<"CreateFailed">(
          [] { return std::expected<std::mutex, bool>(std::in_place); })
          .and_then<"LockFailed">(
              [](std::mutex& mutex)
                  -> ryx::task<std::expected<std::size_t, bool>> {
                const std::scoped_lock lock(mutex);
                co_return std::size_t{1};
              })
          .match([](std::size_t& size) { return size; },
                 ryx::on<"CreateFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"LockFailed">([](auto&) { return std::size_t{0}; }));

  std::optional<std::size_t> output;
  check(_complete(std::move(pending), output).done());
  check(output == 1);
}

ryx::task<std::expected<void, FetchError>> _offline()
{
  co_return std::unexpected(FetchError::unavailable);
}

Run _resolves_async_void_failure(bool& checked)
{
  const auto outcome =
      co_await ryx::step<"Offline">(_offline).ctx("fetching").resolve();
  check(!outcome);
  const auto& error =
      check_alternative<ryx::Failure<"Offline", FetchError>>(outcome.error());
  check(error.cause == FetchError::unavailable);
  check(error.ctx == std::vector<std::string>{"fetching"});
  checked = true;
}

Run _matches_async_void_success(bool& checked)
{
  const auto stage = []() -> ryx::task<std::expected<void, bool>> {
    co_return std::expected<void, bool>{};
  };
  co_await ryx::step<"VoidFailed">(stage).match(
      [&] { checked = true; }, ryx::on<"VoidFailed">([](auto&) { check(false); }));
}

Run _skip_publication_after_failed_fetch(Event& event, std::string& output)
{
  const auto result =
      co_await ryx::step<"PrepareFailed">([] {
        return std::expected<std::string, std::errc>("fetch in progress");
      })
          .and_then<"FetchFailed">(
              [&](const std::string& status)
                  -> ryx::task<std::expected<void, std::errc>> {
                output = status;
                co_await event;
                co_return std::unexpected(std::errc::io_error);
              })
          .and_then<"PublishFailed">([&] {
            output = "published";
            return std::expected<void, std::errc>{};
          })
          .resolve();
  check(!result);
  using FetchFailure = ryx::Failure<"FetchFailed", std::errc>;
  check(check_alternative<FetchFailure>(result.error()).cause ==
        std::errc::io_error);
}

void _async_failure_skips_later_stages()
{
  Event event;
  std::string output;
  const auto run = _skip_publication_after_failed_fetch(event, output);
  check(static_cast<bool>(event.waiting));
  check(output == "fetch in progress");
  event.signal();
  check(run.done());
  check(output == "fetch in progress");
}

auto _port_prefix(std::optional<int> port)
{
  return ryx::step<"ReadPortFailed">([port]() -> std::expected<int, std::errc> {
           if (!port) {
             return std::unexpected(std::errc::no_message);
           }
           return *port;
         })
      .and_then<"ValidatePortFailed">(
          [](int value) -> std::expected<int, std::errc> {
            if (value < 1 || value > 65535) {
              return std::unexpected(std::errc::result_out_of_range);
            }
            return value;
          });
}

void _resolving_prefix_returns_only_its_value_and_tags()
{
  auto result = _port_prefix(8080).resolve();
  static_assert(std::same_as<decltype(result), PortOutcome>);
  check(result && *result == 8080);
}

Run _resolve_invalid_port(std::optional<int>& published_port)
{
  const auto acknowledge = []() -> ryx::task<std::expected<void, std::errc>> {
    co_return std::expected<void, std::errc>{};
  };
  auto pending = _port_prefix(65536)
                     .and_then<"PublishPortFailed">([&](int port) {
                       published_port = port;
                       return acknowledge();
                     })
                     .resolve();
  using PublishPortFailure = ryx::Failure<"PublishPortFailed", std::errc>;
  using Outcome =
      ryx::Result<void, std::variant<ReadPortFailure, ValidatePortFailure,
                                     PublishPortFailure>>;
  static_assert(std::same_as<decltype(pending), ryx::task<Outcome>>);
  const auto result = co_await std::move(pending);
  check(!result);
  check(check_alternative<ValidatePortFailure>(result.error()).cause ==
        std::errc::result_out_of_range);
}

void _sync_failure_skips_async_suffix()
{
  std::optional<int> published_port;
  check(_resolve_invalid_port(published_port).done());
  check(!published_port);
}

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)

constexpr std::string_view THROWN_MESSAGE = "reading from a closed stream";

ryx::task<void> _throw_after_signal(Event& event)
{
  co_await event;
  throw std::runtime_error(std::string(THROWN_MESSAGE));
}

Run _observe_exception(ryx::task<void> pending, bool& caught)
{
  try {
    co_await std::move(pending);
  }
  catch (const std::runtime_error& error) {
    caught = error.what() == THROWN_MESSAGE;
  }
  co_return;
}

void _check_exception_after_signal(Event& event, ryx::task<void> pending)
{
  bool caught = false;
  const auto run = _observe_exception(std::move(pending), caught);
  check(static_cast<bool>(event.waiting));
  check(!caught);
  event.signal();
  check(run.done());
  check(caught);
}

void _await_rethrows_stage_and_handler_exceptions()
{
  Event stage_event;
  _check_exception_after_signal(
      stage_event,
      ryx::step<"ReadFailed">([&]() -> ryx::task<std::expected<void, FetchError>> {
        co_await _throw_after_signal(stage_event);
        co_return std::expected<void, FetchError>{};
      }).match([] { check(false); }, ryx::on<"ReadFailed">([](auto&) {
                 check(false);
               })));

  Event handler_event;
  _check_exception_after_signal(
      handler_event,
      ryx::step<"ReadFailed">([]() -> std::expected<void, FetchError> {
        return std::unexpected(FetchError::unavailable);
      }).match([] { check(false); }, ryx::on<"ReadFailed">([&](auto&) {
                 return _throw_after_signal(handler_event);
               })));
}

#endif

} // namespace

int main()
{
  _promotes_async_child_and_keeps_parent_storage_alive();
  _awaits_async_success_before_releasing_values();
  _async_failure_handler_promotes_sync_chain_and_owns_cause();
  _promotes_sync_prefix_with_immovable_value();
  _async_failure_skips_later_stages();
  _resolving_prefix_returns_only_its_value_and_tags();
  _sync_failure_skips_async_suffix();

  bool failed = false;
  check(_resolves_async_void_failure(failed).done());
  check(failed);

  bool succeeded = false;
  check(_matches_async_void_success(succeeded).done());
  check(succeeded);
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  _await_rethrows_stage_and_handler_exceptions();
#endif
}
