#include "ryx/ryx.hpp"

#include "check.hpp"

#include <charconv>
#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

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
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), number);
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
  return ryx::run<"ReadFailed">([text] { return _read(text); })
      .next<"ParseFailed">(
          [](std::unique_ptr<std::string>& buffer) { return _parse(*buffer); });
}

void converts_to_tagged_result()
{
  using Outcome =
      ryx::Result<int, std::variant<ryx::Failure<"ReadFailed", ReadError>,
                                    ryx::Failure<"ParseFailed", std::errc>>>;

  static_assert(std::same_as<decltype(_config("42"))::Outcome, Outcome>);
  Outcome success(_config("42"));
  static_assert(std::same_as<decltype(success), Outcome>);
  check(success && *success == 42);

  const ryx::Result read = _config("").ctx("loading settings");
  check(!read);
  const auto& read_failure = check_alternative<
      ryx::Failure<"ReadFailed", ReadError, "", std::tuple<std::string>>>(
      read.error());
  check(read_failure.cause == ReadError::empty);
  check(read_failure.ctx == std::tuple{"loading settings"});

  const Outcome parse(_config("bad"));
  check(!parse);
  check(check_alternative<ryx::Failure<"ParseFailed", std::errc>>(parse.error())
            .cause == std::errc::invalid_argument);
}

void promotes_nested_tags_and_context()
{
  auto plan =
      ryx::run<"ReadFailed">([] { return _read("wrong"); })
          .next([](std::unique_ptr<std::string>& buffer) {
            return ryx::run<"ParseFailed">([&buffer] { return _parse(*buffer); })
                .ctx("parsing");
          })
          .ctx("loading");

  const auto description =
      std::move(plan).match([](int&) { return std::vector<std::string>{}; },
                            ryx::on<"ReadFailed">([](auto& failure) {
                              return std::apply(
                                  [](const auto&... frames) {
                                    return std::vector<std::string>{frames...};
                                  },
                                  failure.ctx);
                            }),
                            ryx::on<"ParseFailed">([](auto& failure) {
                              check(failure.cause == std::errc::invalid_argument);
                              return std::apply(
                                  [](const auto&... frames) {
                                    return std::vector<std::string>{frames...};
                                  },
                                  failure.ctx);
                            }));

  check(description == std::vector<std::string>{"loading", "parsing"});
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
  return ryx::run<"ReadFailed">([text] { return _read(text); })
      .next([](const std::unique_ptr<std::string>& input) {
        return ryx::run<"ChoiceFailed">([&input] { return _choose(*input); });
      });
}

void preserves_nested_success_and_failure_variants()
{
  using ReadFailure = ryx::Failure<"ReadFailed", ReadError>;
  using ChoiceFailure = ryx::Failure<"ChoiceFailed", std::errc>;
  using Outcome = ryx::Result<Choice, std::variant<ReadFailure, ChoiceFailure>>;
  static_assert(std::same_as<decltype(_choice_chain(""))::Outcome, Outcome>);

  const Outcome numeric(_choice_chain("0"));
  const Outcome automatic(_choice_chain("auto"));
  check(numeric && check_alternative<int>(*numeric) == 0);
  check(automatic && check_alternative<std::string>(*automatic) == "auto");

  const Outcome empty(_choice_chain(""));
  const Outcome invalid(_choice_chain("bad"));
  check(!empty &&
        check_alternative<ReadFailure>(empty.error()).cause == ReadError::empty);
  check(!invalid && check_alternative<ChoiceFailure>(invalid.error()).cause ==
                        std::errc::invalid_argument);
}

} // namespace

int main()
{
  converts_to_tagged_result();
  promotes_nested_tags_and_context();
  preserves_nested_success_and_failure_variants();
}
