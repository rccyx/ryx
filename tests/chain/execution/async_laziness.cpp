#include "ryx/ryx.hpp"

#include "check.hpp"
#include "start_awaiting.hpp"

#include <concepts>
#include <cstddef>
#include <expected>
#include <optional>
#include <string_view>
#include <utility>

namespace {

void _async_error_arm_keeps_sync_success_lazy()
{
  std::string_view publication;
  auto pending =
      ryx::run<"ReadFailed">([&] {
        publication = "read";
        return std::expected<std::size_t, bool>(42);
      })
          .match(
              [&](std::size_t rows) {
                check(publication == "read");
                publication = "published";
                return rows;
              },
              ryx::on<"ReadFailed">([](const auto&) -> ryx::task<std::size_t> {
                check(false);
                co_return 0;
              }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(publication.empty());
  std::optional<std::size_t> rows;
  check(capture_awaited(std::move(pending), rows).done());
  check(rows == 42);
  check(publication == "published");
}

void _discarded_chain_does_not_execute()
{
  bool started = false;
  {
    auto chain = ryx::run<"StartFailed">([&] {
                   started = true;
                   return std::expected<int, bool>(42);
                 })
                     .next<"AsyncFailed">(
                         [](int value) -> ryx::task<std::expected<int, bool>> {
                           co_return value;
                         });
    check(!started);
    static_cast<void>(chain);
  }
  check(!started);
}

} // namespace

int main()
{
  _async_error_arm_keeps_sync_success_lazy();
  _discarded_chain_does_not_execute();
}
