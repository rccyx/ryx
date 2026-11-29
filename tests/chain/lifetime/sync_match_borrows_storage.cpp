#include "ryx/ryx.hpp"

#include "check.hpp"

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>

namespace {

void _matches_while_borrowed_storage_is_alive()
{
  auto report = [](auto&) {
    return std::size_t{0};
  };

  const auto length =
      ryx::run<"ReadFailed">([] {
        return std::expected<std::unique_ptr<std::string>, bool>(
            std::make_unique<std::string>("settings"));
      })
          .next<"ViewFailed">([](std::unique_ptr<std::string>& buffer)
                                  -> std::expected<std::string_view, std::errc> {
            return *buffer;
          })
          .match(
              [](std::string_view& view) {
                check(view == "settings");
                return view.size();
              },
              ryx::on<"ViewFailed">(report), ryx::on<"ReadFailed">(report));

  check(length == 8);
}

} // namespace

int main()
{
  _matches_while_borrowed_storage_is_alive();
}
