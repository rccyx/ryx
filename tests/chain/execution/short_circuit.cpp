#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <expected>
#include <string>
#include <system_error>
#include <utility>

namespace {

void _runs_lazily_and_skips_after_void_failure()
{
  std::string output;
  auto plan = ryx::run<"WriteFailed">([&]() -> std::expected<void, std::errc> {
                output = "partial";
                return std::unexpected(std::errc::io_error);
              }).next<"FinishFailed">([&]() -> std::expected<void, std::errc> {
    output = "complete";
    return {};
  });

  check(output.empty());
  using Outcome = decltype(plan)::Outcome;
  check(!static_cast<Outcome>(std::move(plan)));
  check(output == "partial");
}

StartedCoroutine _skip_publication_after_failed_fetch(ManualEvent& event,
                                                      std::string& output)
{
  const auto result =
      co_await ryx::run<"PrepareFailed">([] {
        return std::expected<std::string, std::errc>("fetch in progress");
      })
          .next<"FetchFailed">([&](const std::string& status)
                                   -> ryx::task<std::expected<void, std::errc>> {
            output = status;
            co_await event;
            co_return std::unexpected(std::errc::io_error);
          })
          .next<"PublishFailed">([&] {
            output = "published";
            return std::expected<void, std::errc>{};
          });
  check(!result);
  using FetchFailure = ryx::Failure<"FetchFailed", std::errc>;
  check(check_alternative<FetchFailure>(result.error()).cause ==
        std::errc::io_error);
}

void _async_failure_skips_later_stages()
{
  ManualEvent event;
  std::string output;
  const auto run = _skip_publication_after_failed_fetch(event, output);
  check(event.has_waiter());
  check(output == "fetch in progress");
  event.signal();
  check(run.done());
  check(output == "fetch in progress");
}

} // namespace

int main()
{
  _runs_lazily_and_skips_after_void_failure();
  _async_failure_skips_later_stages();
}
