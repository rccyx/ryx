#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <expected>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace {

using ReadPortFailure = ryx::Failure<"ReadPortFailed", std::errc>;
using ValidatePortFailure = ryx::Failure<"ValidatePortFailed", std::errc>;
using PortOutcome =
    ryx::Result<int, std::variant<ReadPortFailure, ValidatePortFailure>>;

enum class FetchError
{
  unavailable
};

ryx::task<std::expected<void, FetchError>> _offline()
{
  co_return std::unexpected(FetchError::unavailable);
}

Run _resolves_async_void_failure(bool& checked)
{
  const auto outcome =
      co_await ryx::run<"Offline">(_offline).ctx("fetching").resolve();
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
  co_await ryx::run<"VoidFailed">(stage).match(
      [&] { checked = true; }, ryx::on<"VoidFailed">([](auto&) { check(false); }));
}

Run _skip_publication_after_failed_fetch(Event& event, std::string& output)
{
  const auto result =
      co_await ryx::run<"PrepareFailed">([] {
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
  return ryx::run<"ReadPortFailed">([port]() -> std::expected<int, std::errc> {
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

} // namespace

int main()
{
  _async_failure_skips_later_stages();
  _resolving_prefix_returns_only_its_value_and_tags();
  _sync_failure_skips_async_suffix();

  bool failed = false;
  check(_resolves_async_void_failure(failed).done());
  check(failed);

  bool succeeded = false;
  check(_matches_async_void_success(succeeded).done());
  check(succeeded);
}
