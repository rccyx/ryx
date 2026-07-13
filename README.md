# ryx

ryx is a header-only C++23 library for chaining calls that can fail. The first failure stops the chain and carries the name of the failing step along with its original error.

## Error handling in C++

An invoice endpoint looks up the session in Redis, then fetches invoices from Postgres. Suppose both clients throw `ConnectionError` on timeout. A single catch block sees the same exception from either call. To distinguish the two, you have to attach that information where the failure happens. Add another throwing call and the compiler lets the existing catch block stand.

`std::expected<T, E>` puts success and failure in the return type. Return a `T` on success or `std::unexpected(error)` on failure. The caller checks the return value and can read the error with `.error()`. With `.and_then()`, the next call runs only on success.

## What plain `std::expected` leaves to the caller

Standard `.and_then()` requires the same error type on both sides. If the Redis and Postgres calls both return `std::error_code` as their error type, the final error can say `timed_out` with no record of which call produced it. You can preserve that information by defining a variant of stage-specific errors and mapping each call's error into it.

ryx builds that variant from the chain. Tag the Redis call `"SessionLookupFailed"` and the Postgres call `"InvoiceQueryFailed"`. Those tags give you two distinct failure types even if both carry the same `std::error_code`. Each stage can keep its own error type.

Use `.resolve()` to return the whole outcome as a `ryx::Result`. Use `.match()` when the caller needs to act on each failure. Add a quota check tagged `"RateLimited"` and the endpoint's existing `.match()` stops compiling until you give that failure an arm.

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
  return ryx::step<"PortParseFailed">([text]() -> ryx::Result<int, std::errc> {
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

Stages can return `ryx::Result<T, E>` or a third-party `std::expected<T, E>` directly. Declare the result type once and use `ryx::ok(value)`, `ryx::ok()` for `void`, and `ryx::err(cause)` in the return branches.

- `ryx::step<"Tag">(fn)` starts a chain with a zero-argument callable. `.and_then<"Tag">(fn)` passes the preceding success value as an lvalue. After a `void` success, the next callable takes no arguments.
- `.and_then(fn)` incorporates a child chain. Tags must be unique across the full chain, including children.
- `ryx::Failure<Tag, E>` stores the original error in `cause`. `.ctx(text)` copies a diagnostic frame into the chain. Frames keep their attachment order, with outer frames before child frames on nested failure.
- `.resolve()` produces `ryx::Result<T, std::variant<Failure<...>, ...>>` with error alternatives in stage order. `.match(ok, arms...)` calls `ok` with the final value as an lvalue, or with no arguments for `void`. Each `ryx::on<"Tag">(fn)` receives its tagged failure as an lvalue. All callbacks must produce the same type, including `void`.

Calls that extend or execute a chain are rvalue-qualified. Use `std::move(chain)` for a named chain. Callables are stored by value, and intermediate values live through terminal handling. Captured references and any borrowed storage returned by a terminal must outlive their use.

## Coroutines

A stage can return `ryx::task<ryx::Result<T, E>>` or `ryx::task<std::expected<T, E>>`. With an async stage, either terminal returns a lazy `ryx::task` and the chain executes sequentially when awaited. A match callback can return `ryx::task<R>` alongside callbacks returning `R`. Any such callback makes the whole match lazy, including when a synchronous callback is selected. The caller supplies scheduling through its awaitables.

In exception-enabled builds, exceptions from stages and callbacks propagate through the terminal call or its `co_await`. Catch specific exceptions at the call site and return `ryx::err(std::current_exception())` from a stage with error type `std::exception_ptr` to preserve the original exception. The library also supports builds with exceptions and RTTI disabled.

## Build

Save the example as `port.cpp` and build from the repository root.

```sh
c++ -std=c++23 -Iinclude port.cpp -o port
```

With CMake 3.25 or newer, link the interface target.

```cmake
add_subdirectory(path/to/ryx)
target_link_libraries(app PRIVATE ryx::ryx)
```

For an installed copy, use `find_package(ryx CONFIG REQUIRED)` to load the same target.

Run `just test` for the default suite and `just no-exceptions` for the build with exceptions and RTTI disabled.

## License

[Apache-2.0](LICENSE)
