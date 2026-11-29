
-> Every operation receives the successful output of the previous operation. If any operation fails, all the subsequent operations are skipped.

The compiler knows every possible failure type before the program runs.

When you write:
auto chain = ryx::run<"A">(first)
    .next<"B">(second)
    .next<"C">(third);


Nothing has executed yet.

Internally, the compiler constructs a nested type approximately like this:
Chain<
    Stage<
        Stage<
            Stage<Start, OperationA>,
            OperationB
        >,
        OperationC
    >
>


Each Stage stores its previous stage and its own callable.

The chain also knows:
- The final successful value type.
- Every possible failure type.
- Whether any stage is asynchronous.
Execution starts when you call .match(), assign the synchronous chain to a ryx::Result, or co_await the asynchronous chain.


Composition means putting reusable chains inside other chains.
auto load_config()
{
    return ryx::run<"ReadFailed">(read_file)
        .next<"ParseFailed">(parse_config);
}

auto startup()
{
    return ryx::run<"InitFailed">(initialize)
        .next([] {
            return load_config();
        })
        .next<"ConnectFailed">(connect);
}


# ryx


ryx is a **C++23 library for typed error handling**. It joins fallible functions and coroutines while preserving each operation's error type. The first failure stops the chain and carries a compile-time tag that tells the caller where it happened.

ryx is header-only and works with **exceptions and RTTI disabled.**

## Demo: A client in three steps

Suppose the application already has `read_file`, `parse_port`, and `connect_port`. All three return `std::expected` and each has its own error type. This uses them directly.

```cpp
#include <ryx/ryx.hpp>

#include <string_view>

auto client_chain(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .next<"ParseFailed">(parse_port)
      .next<"ConnectFailed">(connect_port)
      .ctx("starting client");
}

int client_status(std::string_view path)
{
  return client_chain(path).match(
      [](Socket&) { return 0; },
      // match is exhaustive. removing an arm (or having a typo in the tag, i.e "ReadFled") makes this call fail to compile.
      ryx::on<"ReadFailed">([](const auto& failure) {
        return failure.cause == IoError::permission_denied ? 2 : 1;
      }),
      ryx::on<"ParseFailed">([](const auto&) { return 3; }),
      ryx::on<"ConnectFailed">([](const auto&) { return 4; }));
}
```

If parsing fails, the connection is never attempted. The parse handler receives a `ryx::Failure<"ParseFailed", JsonError>`. Its `cause` is the original `JsonError` and its `ctx` contains `"starting client"`. The handler decides what the caller should see. Here it returns an exit status.

## But Why? The issues with error handling in modern C++

I'll discuss my issues with exceptions, and then we'll go through my issues with `std::expected` which is supposed to solve the exceptions issue.

### Exceptions

Say I'm starting a client. I have to read a config file, parse it, and open a connection. If the file can't be read, I want to stop there and tell the caller what happened. With exceptions, a function like `Config load(const Path& path)` tells me what I get when it works. To figure out what I need to catch, I have to look at what it calls. If a dependency starts throwing a new type, the signature stays the same. My existing catches can still compile, and the new exception can travel past them. If it reaches the top of the thread uncaught, the process terminates.

**What happens on the way up?** Say the socket wrapper catches a timeout and logs it before rethrowing. The connection code does the same, then startup, the service layer, and the request handler. My monitoring now sees five reports for one failed request. If the connection code catches the timeout and returns a default as though it connected, the request handler may never see a failure at all. If a layer throws a new exception with its own message and drops the original cause, I get the report and lose the timeout that explains it. The same problem shows up in Python, JS and Java.

There are build and runtime costs too. A throw can mean a handler search and stack unwinding, which runs destructors along the way.

Another problem for example, is that a coroutine adds another boundary. The operation can fail after the call that created it has returned, and the promise controls where the exception goes. `ryx::task` for example saves it and rethrows it **ONLY** when awaited. If I want the exception in the same exhaustive match as the rest of the client's failures, I catch it at the operation and return it as a typed error.

### Solutions?

Google's C++ style guide rules out exceptions. The guide ties that choice to the cost of making existing code exception-safe. 

Abseil gives APIs `absl::Status` for an operation's outcome and `absl::StatusOr<T>` when success carries a value. A status gives the caller a common error code and diagnostic message. That gives teams a shared format they can return across API boundaries. 

`Boost.Outcome` has `result<T, E>` that carries a value or a typed error. `BOOST_OUTCOME_TRY` returns the failure from the enclosing function or gives the next line the success value. That takes care of the repeated early-return check. 

And so on. But, it turns out, C++23 kind of solved it??

## Some problems with `std::expected`

C++23 gives a standard result type in `std::expected<T, E>`. 

Now I can share it across libraries with different error types. Now I can look at the read function and see that it returns an `IoError` on failure. 

But the parse function might return a `JsonError`, and the connection function might return a `NetError`. Each signature makes sense on its own. Say we put them in one workflow and `std::expected::next()` requires the same error type at every step. So what should startup return? I could pick `std::expected<Socket, StartupError>`, but then I have to define `StartupError`, decide how it holds those causes, and write the conversions.

A stage can use a simple enum and I still need a representation for the whole workflow.

C++23 has no equivalent to Rust's `?` operator, so with explicit checks I have to do that conversion at each call. Read the file, check the result, and return early if it failed. Seems Go'ish a bit doesn't it? 

Then I have to do it again for parsing and the connection. The combined error also has to record which operation failed. If parsing and connecting both return `std::errc::invalid_argument`, the code on its own leaves me guessing which input to fix. If I want a diagnostic that says the client was starting up and failed while parsing its configuration, I have to carry that context with the original error too.

## The same client with plain `std::expected`

These are the application types and functions used in the opening example.

```cpp
#include <expected>
#include <string>
#include <string_view>

enum class IoError { not_found, permission_denied };
enum class JsonError { bad_syntax, missing_field };
enum class NetError { timeout, connection_refused };

struct Socket;

std::expected<std::string, IoError> read_file(std::string_view path);
std::expected<int, JsonError> parse_port(std::string_view json);
std::expected<Socket, NetError> connect_port(int port);
```

An implementation using plain `std::expected` supplies its own operation identifier and combined cause type. Then each error check translates the cause at the point of failure.

```cpp
#include <utility>
#include <variant>

struct StartupError
{
  enum class Operation { read, parse, connect };

  Operation operation;
  std::variant<IoError, JsonError, NetError> cause;
};

std::expected<Socket, StartupError> connect_client_manually(std::string_view path)
{
  using Operation = StartupError::Operation;

  auto text = read_file(path);
  if (!text) {
    return std::unexpected(StartupError{Operation::read, text.error()});
  }

  auto port = parse_port(*text);
  if (!port) {
    return std::unexpected(StartupError{Operation::parse, port.error()});
  }

  auto socket = connect_port(*port);
  if (!socket) {
    return std::unexpected(StartupError{Operation::connect, socket.error()});
  }
  return std::move(*socket);
}

int client_status_manually(std::string_view path)
{
  auto result = connect_client_manually(path);
  if (result) {
    return 0;
  }

  const auto& failure = result.error();
  switch (failure.operation) {
  case StartupError::Operation::read:
    return std::get<IoError>(failure.cause) == IoError::permission_denied ? 2 : 1;
  case StartupError::Operation::parse:
    return 3;
  case StartupError::Operation::connect:
    return 4;
  }
  std::unreachable();
}
```

See? That's the problem.

## What ryx does

`ryx` makes working with `std::expected` way easier. Way better DX.

The opening example keeps the three application functions as they are. ryx uses the tags to build the combined failure type and checks the match arms against that same set of tags. The chain gives you the short-circuit behavior of Rust's `?`, and `.ctx()` records what the application was doing when it failed.

`ctx` if you're familiar with `ænyhow` ctx.

Am I brainrotted with Rust? No actually this is a problem that needs fixing.

## Build a chain

A chain is a value that describes a job you want to run. The job of loading a port has two steps. Read the configuration file, then parse the port from its contents. The parser needs the text from the read, so it should only run if the read succeeds.

```cpp
auto config_port_chain(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .next<"ParseFailed">(parse_port)
      .ctx("loading the listen port");
}
```

`ryx::run<"ReadFailed">(...)` sets up the first call. It takes a callable with no arguments, so a lambda captures the path and calls `read_file(path)` when needed. `.next<"ParseFailed">(parse_port)` says what to do with the text if the read succeeds. Calling `config_port_chain` gives you the chain. The read and the parse are both still waiting to run. That's what lazy means here.

Once the chain runs, a failed read skips the parser. That's short-circuiting. Every successful step gives the next one its value as an lvalue. A successful `void` step just lets the chain continue and the next callable takes no arguments.

### Why give each step a tag?

`"ReadFailed"` and `"ParseFailed"` name the operations that can fail. The name matters even when two functions use the same error type. If both return `std::errc::invalid_argument`, the code is the same and the action you take can differ. A tag lets you tell which one returned it.

ryx attaches the tag to the original error. A parse failure in this example has type `ryx::Failure<"ParseFailed", JsonError>`. Its `tag()` returns `"ParseFailed"` and its `cause` is the `JsonError` from `parse_port`. When you use `.match()`, the compiler checks your handler names against the tags in the chain. Writing `"ParseFaled"` in the handler leaves `"ParseFailed"` unhandled and the code fails to compile.

### Attach an error message

```cpp
auto config_chain(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .msg<"Unable to read configuration">()
      .next<"ParseFailed">(parse_port)
      .msg<"Invalid configuration format">()
      .ctx("starting client");
}
```

`.msg<"...">()` attaches one optional, nonempty compile-time message to the
latest tagged operation. A second message for the same operation or a message
on an untagged child chain fails to compile. Context calls do not reset the
message slot.

`failure.msg()` returns a static string view, empty when no message was attached.
The message occupies no per-instance storage. An explicitly typed error handler
for a stage with a message takes `ryx::Failure<Tag, E, Message>&` (or a const
reference). Generic `auto&` handlers work with either form. The original typed
cause remains in `failure.cause`.

### Add context for the caller

`.ctx("loading the listen port")` tells the caller why the program was reading and parsing that file. The tag identifies the failed step. The context describes the larger job it happened in. That lets you reuse the same read function in different parts of an application and still see what each call was trying to do.

`.ctx(text)` copies the text into the chain. A failure carries the attached strings in `failure.ctx`. Attach any number of strings in the order you want to read them.
Context applies to the entire chain, regardless of where the calls appear.
When a child chain fails, the parent context comes before the child's context.
A successful child's context is not carried into later stages. A chain with
no context has no context vector. The first `.ctx()` changes the chain type.

## Run the chain

Return a chain directly to keep composing it. Assign a synchronous chain to `ryx::Result` to execute it, use `.match()` to handle the outcome, or await an asynchronous chain directly.

### Return an outcome

```cpp
#include <variant>

using ConfigPort = ryx::Result<
    int, std::variant<ryx::Failure<"ReadFailed", IoError>,
                      ryx::Failure<"ParseFailed", JsonError>>>;

ConfigPort load_port(std::string_view path)
{
  return config_port_chain(path);
}
```

Use class template argument deduction when the return type is already known
from the chain:

```cpp
ryx::Result port = config_port_chain(path);
```

An asynchronous chain converts to a lazy `ryx::task<Outcome>` or can be awaited
directly. A function returning that task type can return the chain itself.

If the chain succeeds, the result contains the port. If it fails, the result contains one tagged failure. ryx builds that variant from the steps you declared, in their order.

### Handle the outcome with `.match()`

```cpp
int config_status(std::string_view path)
{
  return config_port_chain(path).match(
      [](int) { return 0; },
      ryx::on<"ReadFailed">([](const auto&) { return 1; }),
      ryx::on<"ParseFailed">([](const auto&) { return 2; }));
}
```

The first callable handles success. The `ryx::on<"Tag">(fn)` calls supply one handler per failure tag. Exactly one handler runs and its return value becomes the result of `.match()`, so the handlers must agree on a return type. Here that's `int`. The success handler receives the port as an lvalue, or no argument if the chain succeeds with `void`. On failure the chosen handler receives the tagged error as an lvalue and can use its cause to decide what to return.

For a named chain, use `std::move(chain)` to extend or run it. The chain stores its callables by value and keeps intermediate results alive through the final handler, including across suspension. You need to keep anything they capture by reference alive until execution finishes. If a `std::string_view` points into an intermediate result, return an owned string so the caller can use it after the chain finishes.

## Write a stage

`ryx::ok` and `ryx::err` are optional syntactic sugar. They make the two return branches read as success and failure. If a function already returns `std::expected<T, E>`, pass it straight into the chain. You can mix it with `ryx::Result<T, E>` in the same chain.

Under the hood, `ryx::Result` stores its outcome in a `std::expected`. `ryx::ok(value)` wraps the value in a success marker that `ryx::Result` accepts. `ryx::err(cause)` returns a `std::unexpected` holding that cause, so it works with either return type.

The same port check works either way.

```cpp
#include <ryx/ryx.hpp>

#include <expected>
#include <system_error>

std::expected<int, std::errc> check_port_expected(int port)
{
  if (port < 1 || port > 65535) {
    return std::unexpected(std::errc::result_out_of_range);
  }
  return port;
}

ryx::Result<int, std::errc> check_port_ryx(int port)
{
  if (port < 1 || port > 65535) {
    return ryx::err(std::errc::result_out_of_range);
  }
  return ryx::ok(port);
}
```

The tag comes from `run<"Tag">` or `next<"Tag">`. Pass just the original cause to `err`.

For a successful `void` stage, use `return {};` with `std::expected<void, E>` or `return ryx::ok();` with `ryx::Result<void, E>`. If you write a lambda with `ryx::ok(42)`, declare its return type as something like `-> ryx::Result<int, std::errc>`. The `ok` call supplies the value and the return type supplies the error type.

## Put one chain inside another

The port lookup can also be one part of a bigger job. Say the caller has a `find_config_path` function that returns `std::expected<std::string, std::errc>`. It wants to find the path and then use the chain we already wrote.

```cpp
auto configured_port_chain()
{
  return ryx::run<"ConfigPathFailed">(find_config_path)
      .next(config_port_chain)
      .ctx("starting client");
}
```

Use `.next(fn)` without a tag when the function returns a child chain. The parent finds the path and passes it to `config_port_chain`. The child runs as part of the parent and gives it back the parsed port. If finding the path fails, the child never starts. And even if the child fails, the parent carries that failure to the end.

The composed chain can fail with `"ConfigPathFailed"`, `"ReadFailed"`, or `"ParseFailed"`. The caller can handle all three in one match. Tags must be unique across the whole chain, including all children. This lets one tag identify one operation even when two operations share a cause type.

## Mixing sync and async

A coroutine stage returns `ryx::task<ryx::Result<T, E>>` or `ryx::task<std::expected<T, E>>`. An async stage or child promotes the entire chain. Awaiting the chain or its match task starts the work, including the synchronous prefix. Execution remains sequential.

- `co_await chain` produces the same typed `Result` that a synchronous chain converts to. Await a named chain with `co_await std::move(chain)`.
- An async `.match()` returns a `ryx::task<R>`. Each handler can return `R` or `ryx::task<R>`. A single task-returning handler makes the match lazy, even when all stages and the selected handler are synchronous.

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
      .next<"PortOutOfRange">(check_port)
      .match([] { return 0; },
             ryx::on<"PortParseFailed">([](const auto&) { return 1; }),
             ryx::on<"PortOutOfRange">([](const auto&) -> ryx::task<int> {
               co_return 2;
             }));
}
```

This coroutine completes immediately. A stage waiting for I/O can await an object provided by the application or its I/O library. Tasks are move-only and consumable once. Await a named task with `co_await std::move(pending)`.

## Wrapping throwing code

Catch the specific exception at the call site and return `ryx::err(std::current_exception())` from a stage whose error type is `std::exception_ptr`. The exception pointer preserves the original exception and any nested causes.

```cpp
#include <ryx/ryx.hpp>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <utility>

auto config_size(const std::filesystem::path& path)
{
  auto chain = ryx::run<"ConfigSizeFailed">(
             [&path]() -> ryx::Result<std::uintmax_t, std::exception_ptr> {
               try {
                 return ryx::ok(std::filesystem::file_size(path));
               }
               catch (const std::filesystem::filesystem_error&) {
                 return ryx::err(std::current_exception());
               }
             })
      .ctx("reading configuration");
  return decltype(chain)::Outcome(std::move(chain));
}
```

The `try` and `catch` do the exception handling. The return helpers just spell out the two branches. With a `std::expected<std::uintmax_t, std::exception_ptr>` return type, the same callback can return `std::filesystem::file_size(path)` on success and `std::unexpected(std::current_exception())` in the catch.

For an async call, put its `co_await` inside the `try` block and `co_return` the result. An exception that escapes a stage or match handler propagates out of the synchronous terminal call or is rethrown when its task is awaited. Use explicit failure values in code compiled with exceptions disabled.

An application that wraps a throwing invoice query can render the failure this way. The tagged operation supplies the message, the chain supplies its context, and the captured exception supplies the nested cause messages. A failed query skips publication.

```text
executed prepare
executed query
resuming query
Could not load invoices [QueryFailed]
  context: serving invoice request
  context: reading invoice rows
  caused by: database query failed
  caused by: network timeout
```

## Using ryx in a project

Include `<ryx/ryx.hpp>` and compile with a C++23 compiler and standard library. Point the compiler at the checkout's `include/` directory or add the checkout with CMake's `add_subdirectory` and link `ryx::ryx`.

## Performance

Run `just bench` for timing, allocations and object sizes. See the [benchmark commands](benchmarks/README.md) for the workload matrix and footprint probe.

## License

[Apache-2.0](LICENSE)
