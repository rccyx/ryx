#include "ryx/ryx.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

enum class LookupError
{
  missing
};

enum class AuthError
{
  rejected
};

struct User
{
  int id;
};

struct Session
{
  int id;
};

struct LoginData
{
  User user;
  Session session;
};

std::expected<User, LookupError> _find_user(int id)
{
  if (id == 0) {
    return std::unexpected(LookupError::missing);
  }
  return User{id};
}

ryx::Result<User, AuthError> _authenticate(User& user, std::string_view password)
{
  if (password != "valid") {
    return ryx::err(AuthError::rejected);
  }
  return ryx::ok(std::move(user));
}

std::expected<Session, bool> _session(const User& user)
{
  return Session{user.id + 1};
}

auto _login(int id, std::string password)
{
  return ryx::run<"LookupFailed">([id] { return _find_user(id); })
      .next<"AuthenticationFailed">([password = std::move(password)](User& user) {
        return _authenticate(user, password);
      })
      .msg<"invalid credentials">()
      .next([](User& user) {
        return ryx::run<"SessionFailed">([&user] {
                 return _session(user).transform([&user](Session session) {
                   return LoginData{std::move(user), session};
                 });
               })
            .next<"TokenFailed">([](LoginData& data) -> ryx::Result<int, bool> {
              auto values = std::tie(data.user.id, data.session.id);
              return ryx::ok(std::get<0>(values) + std::get<1>(values));
            })
            .ctx("creating session");
      })
      .ctx("login");
}

using LookupFailure = ryx::Failure<"LookupFailed", LookupError>;
using AuthFailure =
    ryx::Failure<"AuthenticationFailed", AuthError, "invalid credentials">;
using SessionFailure = ryx::Failure<"SessionFailed", bool>;
using TokenFailure = ryx::Failure<"TokenFailed", bool>;
using Outcome = ryx::Result<
    int, std::variant<LookupFailure, AuthFailure, SessionFailure, TokenFailure>>;

void _passes_captured_and_structured_values_between_mixed_stages()
{
  auto plan = _login(20, "valid");
  static_assert(std::same_as<decltype(plan)::Outcome, Outcome>);
  ryx::Result result = std::move(plan);
  check(result && *result == 41);

  auto native = std::move(result).and_then(
      [](int value) -> std::expected<std::string, Outcome::error_type> {
        return std::to_string(value);
      });
  check(native && *native == "41");
}

void _preserves_nested_tags_and_messages_when_transforming_outcomes()
{
  const Outcome failure = _login(20, "invalid");
  auto mapped = failure.transform([](int) -> std::string { fail_check(); });
  check(!mapped);
  const auto& error = check_alternative<AuthFailure>(mapped.error());
  check(error.tag() == "AuthenticationFailed");
  check(error.msg() == "invalid credentials");
  check(error.cause == AuthError::rejected);
  check(error.ctx == std::vector<std::string>{"login"});

  auto recovered = failure.or_else(
      [](const Outcome::error_type& errors) -> ryx::Result<int, bool> {
        check(check_alternative<AuthFailure>(errors).cause == AuthError::rejected);
        return ryx::ok(0);
      });
  check(recovered && *recovered == 0);
}

void _matches_native_and_custom_failures_using_the_original_tags()
{
  auto code = [](int id) {
    return _login(id, "invalid")
        .match([](int&) { return 0; }, ryx::on<"LookupFailed">([](auto& failure) {
                 check(failure.cause == LookupError::missing);
                 return 1;
               }),
               ryx::on<"AuthenticationFailed">([](auto& failure) {
                 check(failure.cause == AuthError::rejected);
                 return 2;
               }),
               ryx::on<"SessionFailed">([](auto&) -> int { fail_check(); }),
               ryx::on<"TokenFailed">([](auto&) -> int { fail_check(); }));
  };
  check(code(0) == 1);
  check(code(20) == 2);
}

} // namespace

int main()
{
  _passes_captured_and_structured_values_between_mixed_stages();
  _preserves_nested_tags_and_messages_when_transforming_outcomes();
  _matches_native_and_custom_failures_using_the_original_tags();
}
