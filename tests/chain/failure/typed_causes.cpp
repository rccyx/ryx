#include "ryx/ryx.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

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

auto _connect(ServiceError error)
{
  return ryx::run<"ConnectFailed">([error = std::move(error)]() mutable
                                       -> std::expected<void, ServiceError> {
           return std::unexpected(std::move(error));
         })
      .ctx("connecting");
}

auto _open_database(ServiceError error)
{
  return ryx::run<"DatabaseLookupFailed">(
             [] { return std::expected<void, std::errc>{}; })
      .next([error = std::move(error)]() mutable {
        return _connect(std::move(error));
      })
      .ctx("opening the database");
}

void preserves_five_typed_causes_through_nested_steps()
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

  auto plan = ryx::run<"ReadSettingsFailed">(
                  [] { return std::expected<void, std::errc>{}; })
                  .next([error = std::move(error)]() mutable {
                    return _open_database(std::move(error));
                  })
                  .ctx("starting the service");

  using ConnectFailure =
      ryx::Failure<"ConnectFailed", ServiceError, "",
                   std::tuple<std::string, std::string, std::string>>;
  using Outcome =
      ryx::Result<void,
                  std::variant<ryx::Failure<"ReadSettingsFailed", std::errc, "",
                                            std::tuple<std::string>>,
                               ryx::Failure<"DatabaseLookupFailed", std::errc, "",
                                            std::tuple<std::string, std::string>>,
                               ConnectFailure>>;
  static_assert(std::same_as<decltype(plan)::Outcome, Outcome>);
  const Outcome outcome(std::move(plan));
  check(!outcome);
  const auto& failure = check_alternative<ConnectFailure>(outcome.error());
  check(failure.ctx ==
        std::tuple{"starting the service", "opening the database", "connecting"});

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
  preserves_five_typed_causes_through_nested_steps();
}
