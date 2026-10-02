#include "ryx/ryx.hpp"

#include "check.hpp"

#include <charconv>
#include <concepts>
#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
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
      .and_then<"ParseFailed">(
          [](std::unique_ptr<std::string>& buffer) { return _parse(*buffer); });
}

void _converts_to_tagged_result()
{
  using Outcome =
      ryx::Result<int, std::variant<ryx::Failure<"ReadFailed", ReadError>,
                                    ryx::Failure<"ParseFailed", std::errc>>>;

  static_assert(std::same_as<decltype(_config("42"))::Outcome, Outcome>);
  Outcome success(_config("42"));
  static_assert(std::same_as<decltype(success), Outcome>);
  check(success && *success == 42);

  const Outcome read(_config("").ctx("loading settings"));
  check(!read);
  const auto& read_failure =
      check_alternative<ryx::Failure<"ReadFailed", ReadError>>(read.error());
  check(read_failure.cause == ReadError::empty);
  check(read_failure.ctx == std::vector<std::string>{"loading settings"});

  const Outcome parse(_config("bad"));
  check(!parse);
  check(check_alternative<ryx::Failure<"ParseFailed", std::errc>>(parse.error())
            .cause == std::errc::invalid_argument);
}

void _matches_while_borrowed_storage_is_alive()
{
  auto report = [](auto&) {
    return std::size_t{0};
  };

  const auto length =
      ryx::run<"ReadFailed">([] { return _read("settings"); })
          .and_then<"ViewFailed">(
              [](std::unique_ptr<std::string>& buffer)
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

void _promotes_nested_tags_and_context()
{
  auto plan =
      ryx::run<"ReadFailed">([] { return _read("wrong"); })
          .and_then([](std::unique_ptr<std::string>& buffer) {
            return ryx::run<"ParseFailed">([&buffer] { return _parse(*buffer); })
                .ctx("parsing");
          })
          .ctx("loading");

  const auto description = std::move(plan).match(
      [](int&) { return std::vector<std::string>{}; },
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
  auto plan = ryx::run<"WriteFailed">([&]() -> std::expected<void, std::errc> {
                output = "partial";
                return std::unexpected(std::errc::io_error);
              }).and_then<"FinishFailed">([&]() -> std::expected<void, std::errc> {
    output = "complete";
    return {};
  });

  check(output.empty());
  using Outcome = decltype(plan)::Outcome;
  check(!static_cast<Outcome>(std::move(plan)));
  check(output == "partial");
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
      .and_then([](const std::unique_ptr<std::string>& input) {
        return ryx::run<"ChoiceFailed">([&input] { return _choose(*input); });
      });
}

void _preserves_nested_success_and_failure_variants()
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
  _converts_to_tagged_result();
  _matches_while_borrowed_storage_is_alive();
  _promotes_nested_tags_and_context();
  _runs_lazily_and_skips_after_void_failure();
  _preserves_nested_success_and_failure_variants();
}
