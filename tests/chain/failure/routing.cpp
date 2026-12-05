#include "ryx/ryx.hpp"

#include "check.hpp"

#include <charconv>
#include <concepts>
#include <expected>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <vector>

namespace {

struct Observation
{
  int port = 0;
  std::string_view tag;
  std::errc cause{};
  std::vector<std::string> ctx;

  bool operator==(const Observation&) const = default;
};

auto _decode(const std::string& text)
{
  return ryx::run<"DecodeFailed">([&text]() -> std::expected<int, std::errc> {
           int port = 0;
           const auto [end, error] =
               std::from_chars(text.data(), text.data() + text.size(), port);
           if (error != std::errc{}) {
             return std::unexpected(error);
           }
           if (end != text.data() + text.size()) {
             return std::unexpected(std::errc::invalid_argument);
           }
           return port;
         })
      .next<"RangeFailed">([](int port) -> std::expected<int, std::errc> {
        if (port < 0 || port > 65535) {
          return std::unexpected(std::errc::result_out_of_range);
        }
        return port;
      })
      .ctx("decoding");
}

std::expected<std::string, std::errc> _read_port_text(std::string_view input)
{
  if (input.empty()) {
    return std::unexpected(std::errc::no_message);
  }
  return std::string(input);
}

std::expected<int, std::errc> _check_bind(int port)
{
  if (port == 22) {
    return std::unexpected(std::errc::permission_denied);
  }
  return port;
}

void routes_each_failure_and_keeps_exact_types()
{
  struct Case
  {
    std::string_view input;
    Observation terminal;
  };

  const std::vector<Case> cases = {
      {.input = "",
       .terminal = {.tag = "InputMissing",
                    .cause = std::errc::no_message,
                    .ctx = {"config", "port"}}                           },
      {.input = "80x",
       .terminal = {.tag = "DecodeFailed",
                    .cause = std::errc::invalid_argument,
                    .ctx = {"config", "port", "decoding"}}               },
      {.input = "70000",
       .terminal = {.tag = "RangeFailed",
                    .cause = std::errc::result_out_of_range,
                    .ctx = {"config", "port", "decoding"}}               },
      {.input = "22",
       .terminal = {.tag = "BindFailed",
                    .cause = std::errc::permission_denied,
                    .ctx = {"config", "port"}}                           },
      {.input = "0",     .terminal = {.port = 0, .tag = {}, .ctx = {}}   },
      {.input = "8080",  .terminal = {.port = 8080, .tag = {}, .ctx = {}}},
  };

  for (const auto& entry : cases) {
    std::vector<Observation> observed;
    const auto report =
        [&]<ryx::FixedString Tag, class Context>(
            const ryx::Failure<Tag, std::errc, "", Context>& error) {
          static_assert(std::same_as<decltype(error.cause), std::errc>);
          observed.push_back({.tag = error.tag(),
                              .cause = error.cause,
                              .ctx = std::apply(
                                  [](const auto&... frames) {
                                    return std::vector<std::string>{frames...};
                                  },
                                  error.ctx)});
        };
    ryx::run<"InputMissing">([&] { return _read_port_text(entry.input); })
        .next(_decode)
        .next<"BindFailed">(_check_bind)
        .ctx("config")
        .ctx("port")
        .match(
            [&](auto& port) {
              static_assert(std::same_as<decltype(port), int&>);
              observed.push_back({.port = port, .tag = {}, .ctx = {}});
            },
            ryx::on<"BindFailed">(report), ryx::on<"RangeFailed">(report),
            ryx::on<"DecodeFailed">(report), ryx::on<"InputMissing">(report));

    check(observed == std::vector{entry.terminal});
  }
}

} // namespace

int main()
{
  routes_each_failure_and_keeps_exact_types();
}
