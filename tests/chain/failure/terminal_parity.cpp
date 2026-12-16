#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <expected>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using Owner = std::unique_ptr<std::errc>;
using Read = std::expected<int, Owner>;
using ReadFailure = ryx::Failure<"ReadFailed", Owner, "Cannot read archive",
                                 std::tuple<std::string, std::string>>;

Read _unreadable_archive()
{
  return std::unexpected(std::make_unique<std::errc>(std::errc::io_error));
}

template <class ReadArchive> auto _load_archive(ReadArchive read, bool& published)
{
  return ryx::run<"OpenFailed">([] { return std::expected<void, std::errc>{}; })
      .next([read = std::move(read)]() mutable {
        return ryx::run<"ReadFailed">(std::move(read))
            .template msg<"Cannot read archive">()
            .ctx("reading archive.2026.tar.gz");
      })
      .template next<"PublishFailed">(
          [&published](int) {
            published = true;
            return std::expected<void, std::errc>{};
          })
      .ctx("restoring backup");
}

void _check_read_failure(const ReadFailure& failure)
{
  check(failure.tag() == "ReadFailed");
  check(failure.msg() == "Cannot read archive");
  check(failure.cause && *failure.cause == std::errc::io_error);
  check(failure.ctx ==
        std::tuple{"restoring backup", "reading archive.2026.tar.gz"});
}

StartedCoroutine _await_failed_archive(ManualEvent& ready)
{
  bool published = false;
  const auto outcome = co_await _load_archive(
      [&]() -> ryx::task<Read> {
        co_await ready;
        co_return _unreadable_archive();
      },
      published);
  check(!outcome && !published);
  _check_read_failure(check_alternative<ReadFailure>(outcome.error()));
}

void nested_failure_keeps_its_identity_across_terminals()
{
  bool published = false;
  bool unexpected = false;
  const auto unexpected_branch = [&](auto&&...) {
    unexpected = true;
    return false;
  };
  const bool handled =
      _load_archive(_unreadable_archive, published)
          .match(unexpected_branch, ryx::on<"OpenFailed">(unexpected_branch),
                 ryx::on<"ReadFailed">([](const ReadFailure& failure) {
                   _check_read_failure(failure);
                   return true;
                 }),
                 ryx::on<"PublishFailed">(unexpected_branch));
  check(handled && !unexpected && !published);

  const ryx::Result outcome = _load_archive(_unreadable_archive, published);
  check(!outcome && !published);
  _check_read_failure(check_alternative<ReadFailure>(outcome.error()));

  ManualEvent ready;
  const auto run = _await_failed_archive(ready);
  check(ready.has_waiter());
  ready.signal();
  check(run.done());
}

} // namespace

int main()
{
  nested_failure_keeps_its_identity_across_terminals();
}
