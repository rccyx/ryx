#include "check.hpp"
#include "ryx/ryx.hpp"

#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
#  include <exception>
#  include <stdexcept>
#endif

namespace {

enum class ReadError
{
  empty
};

std::expected<std::unique_ptr<std::string>, ReadError> _read(std::string_view text)
{
  if (text.empty()) {
    return std::unexpected(ReadError::empty);
  }
  return std::make_unique<std::string>(text);
}

std::expected<int, std::errc> _parse(std::string_view text)
{
  int number = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  if (error != std::errc{}) {
    return std::unexpected(error);
  }
  if (end != text.data() + text.size()) {
    return std::unexpected(std::errc::invalid_argument);
  }
  return number;
}

auto _config(std::string_view text)
{
  return ryx::step<"ReadFailed">([text] { return _read(text); })
      .and_then<"ParseFailed">(
          [](std::unique_ptr<std::string>& buffer) { return _parse(*buffer); });
}

void _resolves_to_expected()
{
  using Outcome = std::expected<int, std::variant<ryx::Failure<"ReadFailed", ReadError>,
                                                  ryx::Failure<"ParseFailed", std::errc>>>;

  auto success = _config("42").resolve();
  static_assert(std::same_as<decltype(success), Outcome>);
  check(success == 42);

  const auto read = _config("").ctx("loading settings").resolve();
  check(!read);
  const auto& read_failure = check_alternative<ryx::Failure<"ReadFailed", ReadError>>(read.error());
  check(read_failure.cause == ReadError::empty);
  check(read_failure.ctx == std::vector<std::string>{"loading settings"});

  const auto parse = _config("bad").resolve();
  check(!parse);
  check(check_alternative<ryx::Failure<"ParseFailed", std::errc>>(parse.error()).cause ==
        std::errc::invalid_argument);
}

void _matches_while_borrowed_storage_is_alive()
{
  auto report = [](auto&) {
    return std::size_t{0};
  };

  const auto length = ryx::step<"ReadFailed">([] { return _read("settings"); })
                          .and_then<"ViewFailed">(
                              [](std::unique_ptr<std::string>& buffer)
                                  -> std::expected<std::string_view, std::errc> { return *buffer; })
                          .match(
                              [](std::string_view& view) {
                                check(view == "settings");
                                return view.size();
                              },
                              ryx::on<"ViewFailed">(report), ryx::on<"ReadFailed">(report));

  check(length == 8);
}

void _promotes_nested_tags_and_context()
{
  auto plan =
      ryx::step<"ReadFailed">([] { return _read("wrong"); })
          .and_then([](std::unique_ptr<std::string>& buffer) {
            return ryx::step<"ParseFailed">([&buffer] { return _parse(*buffer); }).ctx("parsing");
          })
          .ctx("loading");

  const auto description =
      std::move(plan).match([](int&) { return std::vector<std::string>{}; },
                            ryx::on<"ReadFailed">([](auto& failure) { return failure.ctx; }),
                            ryx::on<"ParseFailed">([](auto& failure) {
                              check(failure.cause == std::errc::invalid_argument);
                              return failure.ctx;
                            }));

  check(description == std::vector<std::string>{"loading", "parsing"});
}

void _runs_lazily_and_skips_after_void_failure()
{
  std::string output;
  auto plan = ryx::step<"WriteFailed">([&]() -> std::expected<void, std::errc> {
                output = "partial";
                return std::unexpected(std::errc::io_error);
              }).and_then<"FinishFailed">([&]() -> std::expected<void, std::errc> {
    output = "complete";
    return {};
  });

  check(output.empty());
  check(!std::move(plan).resolve());
  check(output == "partial");
}

template <class T, class Verify> void _check_payload(const T& payload, Verify verify)
{
  auto outcome = ryx::step<"StartFailed">([] { return std::expected<void, bool>{}; })
                     .template and_then<"PayloadFailed">(
                         [&payload] { return std::expected<T, bool>(payload); })
                     .template and_then<"VerifyFailed">([verify](T& value) {
                       return std::expected<bool, bool>(std::invoke(verify, value));
                     })
                     .resolve();

  static_assert(std::same_as<typename decltype(outcome)::value_type, bool>);
  check(outcome == true);
}

void _preserves_empty_false_zero_and_null_payloads()
{
  _check_payload(false, [](bool value) { return !value; });
  _check_payload(0, [](int value) { return value == 0; });
  _check_payload(-0.0, [](double value) { return value == 0.0 && std::signbit(value); });
  _check_payload(std::numeric_limits<double>::quiet_NaN(),
                 [](double value) { return std::isnan(value); });
  _check_payload(std::string{}, [](const std::string& value) { return value.empty(); });
  _check_payload(std::optional<int>{}, [](const std::optional<int>& value) { return !value; });
  _check_payload(static_cast<int*>(nullptr), [](const int* value) { return value == nullptr; });
}

using Choice = std::variant<int, std::string>;

std::expected<Choice, std::errc> _choose(std::string_view text)
{
  if (text == "auto") {
    return std::string(text);
  }
  const auto numeric = _parse(text);
  if (!numeric) {
    return std::unexpected(numeric.error());
  }
  return Choice(*numeric);
}

auto _choice_chain(std::string_view text)
{
  return ryx::step<"ReadFailed">([text] { return _read(text); })
      .and_then([](const std::unique_ptr<std::string>& input) {
        return ryx::step<"ChoiceFailed">([&input] { return _choose(*input); });
      })
      .resolve();
}

void _preserves_nested_success_and_failure_variants()
{
  using ReadFailure = ryx::Failure<"ReadFailed", ReadError>;
  using ChoiceFailure = ryx::Failure<"ChoiceFailed", std::errc>;
  using Outcome = std::expected<Choice, std::variant<ReadFailure, ChoiceFailure>>;
  static_assert(std::same_as<decltype(_choice_chain("")), Outcome>);

  const auto numeric = _choice_chain("0");
  const auto automatic = _choice_chain("auto");
  check(numeric && check_alternative<int>(*numeric) == 0);
  check(automatic && check_alternative<std::string>(*automatic) == "auto");

  const auto empty = _choice_chain("");
  const auto invalid = _choice_chain("bad");
  check(!empty && check_alternative<ReadFailure>(empty.error()).cause == ReadError::empty);
  check(!invalid &&
        check_alternative<ChoiceFailure>(invalid.error()).cause == std::errc::invalid_argument);
}

#if defined(__cpp_exceptions) || defined(_CPPUNWIND)

template <class Exception, class Fn> Exception _check_throws(Fn&& action)
{
  try {
    std::invoke(std::forward<Fn>(action));
  }
  catch (const Exception& error) {
    return error;
  }
  check(false);
  std::unreachable();
}

void _passes_thrown_stage_exceptions_to_the_caller()
{
  _check_throws<std::invalid_argument>([] {
    ryx::step<"ParseFailed">([]() -> std::expected<int, std::errc> {
      return std::stoi("invalid");
    }).match([](int&) { check(false); }, ryx::on<"ParseFailed">([](auto&) { check(false); }));
  });
}

void _can_catch_a_third_party_exception_as_a_tagged_failure()
{
  const auto outcome = ryx::step<"ParseFailed">([]() -> std::expected<int, std::exception_ptr> {
                         try {
                           return std::stoi("invalid");
                         }
                         catch (const std::invalid_argument&) {
                           return std::unexpected(std::current_exception());
                         }
                       }).resolve();
  check(!outcome);
  const auto& failure =
      check_alternative<ryx::Failure<"ParseFailed", std::exception_ptr>>(outcome.error());
  _check_throws<std::invalid_argument>([&] { std::rethrow_exception(failure.cause); });
}

void _value_throws_with_the_resolved_tagged_error()
{
  const auto outcome = _config("bad").resolve();
  using Error = typename decltype(outcome)::error_type;
  const auto thrown =
      _check_throws<std::bad_expected_access<Error>>([&] { static_cast<void>(outcome.value()); });

  const auto& failure = check_alternative<ryx::Failure<"ParseFailed", std::errc>>(thrown.error());
  check(failure.cause == std::errc::invalid_argument);
}

#endif

} // namespace

int main()
{
  _resolves_to_expected();
  _matches_while_borrowed_storage_is_alive();
  _promotes_nested_tags_and_context();
  _runs_lazily_and_skips_after_void_failure();
  _preserves_empty_false_zero_and_null_payloads();
  _preserves_nested_success_and_failure_variants();
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  _passes_thrown_stage_exceptions_to_the_caller();
  _can_catch_a_third_party_exception_as_a_tagged_failure();
  _value_throws_with_the_resolved_tagged_error();
#endif
}
