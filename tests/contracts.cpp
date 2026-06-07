#include "ryx/ryx.hpp"

#include "check.hpp"

#include <charconv>
#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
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

struct NetworkError
{
  std::errc code;
  std::string host;
  int port;
};

template <class E> struct CausedBy
{
  std::string message;
  E cause;
};

using QueryError = CausedBy<std::unique_ptr<NetworkError>>;
using DatabaseError = CausedBy<QueryError>;
using ConfigurationError = CausedBy<DatabaseError>;
using ServiceError = CausedBy<ConfigurationError>;

auto _decode(const std::string& text)
{
  return ryx::step<"DecodeFailed">([&text]() -> std::expected<int, std::errc> {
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
      .and_then<"RangeFailed">([](int port) -> std::expected<int, std::errc> {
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

void _routes_each_failure_and_keeps_exact_types()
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
        [&]<ryx::FixedString Tag>(const ryx::Failure<Tag, std::errc>& error) {
          static_assert(std::same_as<decltype(error.cause), std::errc>);
          observed.push_back(
              {.tag = error.tag(), .cause = error.cause, .ctx = error.ctx});
        };
    ryx::step<"InputMissing">([&] { return _read_port_text(entry.input); })
        .and_then(_decode)
        .and_then<"BindFailed">(_check_bind)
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

auto _connect(ServiceError error)
{
  return ryx::step<"ConnectFailed">([error = std::move(error)]() mutable
                                        -> std::expected<void, ServiceError> {
           return std::unexpected(std::move(error));
         })
      .ctx("connecting");
}

auto _open_database(ServiceError error)
{
  return ryx::step<"DatabaseLookupFailed">(
             [] { return std::expected<void, std::errc>{}; })
      .and_then([error = std::move(error)]() mutable {
        return _connect(std::move(error));
      })
      .ctx("opening the database");
}

void _preserves_five_typed_causes_through_nested_steps()
{
  auto network = std::make_unique<NetworkError>(
      NetworkError{.code = std::errc::connection_refused,
                   .host = "db.example.com",
                   .port = 5432});
  const auto* original_network = network.get();
  auto error = ServiceError{
      .message = "service unavailable",
      .cause = {.message = "configuration unavailable",
                .cause = {.message = "database unavailable",
                          .cause = {.message = "query could not run",
                                    .cause = std::move(network)}}}
  };

  const auto outcome = ryx::step<"ReadSettingsFailed">(
                           [] { return std::expected<void, std::errc>{}; })
                           .and_then([error = std::move(error)]() mutable {
                             return _open_database(std::move(error));
                           })
                           .ctx("starting the service")
                           .resolve();

  using ConnectFailure = ryx::Failure<"ConnectFailed", ServiceError>;
  using Outcome =
      std::expected<void,
                    std::variant<ryx::Failure<"ReadSettingsFailed", std::errc>,
                                 ryx::Failure<"DatabaseLookupFailed", std::errc>,
                                 ConnectFailure>>;
  static_assert(std::same_as<decltype(outcome), const Outcome>);
  check(!outcome);
  const auto& failure = check_alternative<ConnectFailure>(outcome.error());
  check(failure.ctx == std::vector<std::string>{"starting the service",
                                                "opening the database",
                                                "connecting"});

  const auto& service = failure.cause;
  const auto& settings = service.cause;
  const auto& database = settings.cause;
  const auto& query = database.cause;
  check(service.message == "service unavailable");
  check(settings.message == "configuration unavailable");
  check(database.message == "database unavailable");
  check(query.message == "query could not run");
  check(query.cause && query.cause.get() == original_network);
  check(query.cause->code == std::errc::connection_refused);
  check(query.cause->host == "db.example.com");
  check(query.cause->port == 5432);
}

} // namespace

int main()
{
  _routes_each_failure_and_keeps_exact_types();
  _preserves_five_typed_causes_through_nested_steps();
}
