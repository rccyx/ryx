# ryx

ryx is a header-only C++23 library for chaining calls that can fail. The first failure stops the chain and carries the name of the failing step along with its original error.

## Stage return values

For a stage you write, declare `-> ryx::Result<T, E>` on the callback. Return `ryx::ok(value)` on success, `ryx::ok()` for `Result<void, E>`, or `ryx::err(cause)` on failure. `ok` and `err` construct the two branches of the declared result. A lambda that just says `return ryx::ok(42)` still needs a result type to tell the compiler what `E` is.

If an existing function returns `std::expected<T, E>`, return that object directly from the stage. In a callback declared to return `std::expected`, return a value for success, `{}` for `void` success, or `std::unexpected(cause)` for failure. `ryx::err(cause)` also creates a `std::unexpected`. Use `ryx::Result` when you want the `ryx::ok` helpers.

The two return types can appear in the same chain. The tag on `run` or `and_then` identifies the stage that failed, even when several stages use the same error type. Call `.resolve()` to get a `ryx::Result` and inspect it with `if (result)`, `*result` for a value, or `result.error()` for the tagged failure. Call `.match()` to handle each tag explicitly.

## Example

Parsing a port and checking its range both return `std::errc` on failure. The tag selects which message the program prints.

```cpp
#include <charconv>
#include <cstdio>
#include <ryx/ryx.hpp>
#include <string_view>
#include <system_error>

int main(int argc, char** argv)
{
  if (argc != 2) {
    std::fputs("usage: port NUMBER\n", stderr);
    return 2;
  }

  const std::string_view text = argv[1];
  return ryx::run<"PortParseFailed">([text]() -> ryx::Result<int, std::errc> {
           int port = 0;
           const auto [end, error] =
               std::from_chars(text.data(), text.data() + text.size(), port);
           if (error != std::errc{}) {
             return ryx::err(error);
           }
           if (end != text.data() + text.size()) {
             return ryx::err(std::errc::invalid_argument);
           }
           return ryx::ok(port);
         })
      .and_then<"PortOutOfRange">([](int port) -> ryx::Result<int, std::errc> {
        if (port < 1 || port > 65535) {
          return ryx::err(std::errc::result_out_of_range);
        }
        return ryx::ok(port);
      })
      .match(
          [](int port) {
            std::printf("%d\n", port);
            return 0;
          },
          ryx::on<"PortParseFailed">(
              [](const ryx::Failure<"PortParseFailed", std::errc>& failure) {
                std::fputs(failure.cause == std::errc::result_out_of_range
                               ? "port exceeds the integer range\n"
                               : "port must be a decimal integer\n",
                           stderr);
                return 1;
              }),
          ryx::on<"PortOutOfRange">(
              [](const ryx::Failure<"PortOutOfRange", std::errc>&) {
                std::fputs("port must be between 1 and 65535\n", stderr);
                return 1;
              }));
}
```

## Chain contract

- `ryx::run<"Tag">(fn)` starts a chain with a zero-argument callable. `.and_then<"Tag">(fn)` passes the preceding success value as an lvalue. After a `void` success, the next callable takes no arguments.
- `.and_then(fn)` incorporates a child chain. Tags must be unique across the full chain, including children.
- `ryx::Failure<Tag, E>` stores the original error in `cause`. `.ctx(text)` copies a diagnostic frame into the chain. Frames keep their attachment order, with outer frames before child frames on nested failure.
- `.resolve()` produces `ryx::Result<T, std::variant<Failure<...>, ...>>` with error alternatives in stage order. `.match(ok, arms...)` calls `ok` with the final value as an lvalue, or with no arguments for `void`. Each `ryx::on<"Tag">(fn)` receives its tagged failure as an lvalue. All callbacks must produce the same type, including `void`.

Calls that extend or execute a chain are rvalue-qualified. Use `std::move(chain)` for a named chain. Callables are stored by value, and intermediate values live through terminal handling. Captured references and any borrowed storage returned by a terminal must outlive their use.

Compose multiple chains by returning each child from an untagged `.and_then(fn)`. In `ryx::run<"LoadFailed">(load).and_then(validate).and_then(publish)`, `validate` and `publish` can each return a chain with several stages. Each child starts with access to the preceding value through its factory callback. The parent resumes with the child's last success value. The final failure type includes tags from every child, and a failure in one child skips later children.

## Async stages and match handlers

A stage becomes async when it returns `ryx::task<ryx::Result<T, E>>` or `ryx::task<std::expected<T, E>>`. Returning a child chain with an async stage has the same effect. Keep sync and async callables in the same chain and `co_await` the terminal. A sync-only chain runs on the terminal call. An async chain starts at `co_await`, including its sync prefix. Stages run in order and the first failure skips the remaining stages.

```cpp
#include <ryx/ryx.hpp>

#include <expected>
#include <system_error>

ryx::task<ryx::Result<void, std::errc>> check_port(int port)
{
  if (port < 1 || port > 65535) {
    co_return ryx::err(std::errc::result_out_of_range);
  }
  co_return ryx::ok();
}

ryx::task<int> port_status(std::expected<int, std::errc> parsed)
{
  co_return co_await ryx::run<"PortParseFailed">([parsed] { return parsed; })
      .and_then<"PortOutOfRange">(check_port)
      .match([] { return 0; },
             ryx::on<"PortParseFailed">([](const auto&) { return 1; }),
             ryx::on<"PortOutOfRange">([](const auto&) -> ryx::task<int> {
               co_return 2;
             }));
}
```

Here `check_port` completes immediately. A stage that waits for I/O uses an awaitable supplied by the application or its I/O library. `ryx::task` supplies coroutine composition. Scheduling comes from the awaitable.

Async `.resolve()` yields the same typed `Result` after `co_await`. Async `.match()` yields the selected handler’s return value. It runs exactly one handler and requires one error arm per tag. Handlers may return `R` or `ryx::task<R>` with the same `R`. A single task-returning handler makes `.match()` lazy even on a sync-only chain and even when a sync handler is selected.

## Wrapping throwing code

Catch the exception you expect at the call site and return `ryx::err(std::current_exception())`. The stage tag identifies the failed operation, `.ctx()` adds diagnostic frames, and the exception pointer preserves the original cause and any nested exceptions.

```cpp
#include <ryx/ryx.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>

auto config_size(const std::filesystem::path& path)
{
  return ryx::run<"ConfigSizeFailed">(
             [&path]() -> ryx::Result<std::uintmax_t, std::exception_ptr> {
               try {
                 return ryx::ok(std::filesystem::file_size(path));
               }
               catch (const std::filesystem::filesystem_error&) {
                 return ryx::err(std::current_exception());
               }
             })
      .ctx("reading configuration")
      .resolve();
}
```

In a coroutine stage, put the throwing `co_await` inside the same `try` block and `co_return` the result. Exceptions that escape a stage or handler propagate through the terminal call or its `co_await`. Builds with exceptions and RTTI disabled use explicit failure values.

### What an exception looks like at the boundary

An application that wraps a throwing invoice query can print a diagnostic like this from its `QueryFailed` match arm. The application supplies the final message, `.ctx()` supplies the operation frames, and the original exception supplies the nested causes.

```text
executed prepare
executed query
resuming query
QueryFailed: could not load invoices
  context: serving invoice request
  context: reading invoice rows
  caused by: database query failed
  caused by: network timeout
```

The query's exception becomes the `QueryFailed` result. That stops the chain before publication. The application's handler decides what to print and which exit status to return.

## License

[Apache-2.0](LICENSE)
