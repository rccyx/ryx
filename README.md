<div align="center">

# **_Ryx_**

**Typed, composable error handling for C++23.**

<br/>

<p align="center">
  <a href="https://github.com/rccyx/ryx/actions/workflows/ci.yml">
    <img src="https://img.shields.io/github/actions/workflow/status/rccyx/ryx/ci.yml?branch=main&style=for-the-badge&color=black&labelColor=111111&logo=githubactions&logoColor=white" alt="CI Status"/>
  </a>
  <a href="#using-ryx-in-a-project">
    <img src="https://img.shields.io/badge/C%2B%2B-23-black?logo=cplusplus&logoColor=white&style=for-the-badge&labelColor=111111" alt="C++23"/>
  </a>
  <a href="https://github.com/rccyx/ryx">
    <img src="https://img.shields.io/github/repo-size/rccyx/ryx?style=for-the-badge&color=black&labelColor=111111&logo=github&logoColor=white" alt="Size"/>
  </a>
  <a href="https://github.com/rccyx/ryx/blob/main/LICENSE">
    <img src="https://img.shields.io/badge/License-Apache--2.0-black?style=for-the-badge&labelColor=111111" alt="License: Apache-2.0"/>
  </a>
</p>

</div>

## Overview

Ryx is a header-only C++23 library for typed error handling and composable fallible operations.

You chain fallible functions and coroutines. Each step keeps its own error type. The first failure stops the chain and reaches the caller as a failure carrying a compile-time tag that names the step.

It works with `std::expected`, runs sync and async steps in one chain, and nests chains inside chains without losing any failure type. It has no dependencies and compiles with exceptions and RTTI disabled.

A chain is a static tree of types. The compiler knows every stage, every return type, every possible failure, and whether the chain is sync or async, before the program runs.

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
      // match is exhaustive. Removing an arm, or a typo in a tag ("ReadFled"),
      // makes this call fail to compile.
      ryx::on<"ReadFailed">([](const auto& failure) {
        return failure.cause == IoError::permission_denied ? 2 : 1;
      }),
      ryx::on<"ParseFailed">([](const auto&) { return 3; }),
      ryx::on<"ConnectFailed">([](const auto&) { return 4; }));
}
```

`read_file`, `parse_port` and `connect_port` are plain application functions returning `std::expected`, each with its own error type. They're used as they are. There are no wrapper types, no conversion functions and no combined error enum.

If parsing fails, the connection is never attempted. The parse handler receives a `ryx::Failure<"ParseFailed", JsonError>`. Its `cause` is the original `JsonError` and its `ctx` contains `"starting client"`. The handler decides what the caller sees. Here it returns an exit status.

## Table of contents

- [Overview](#overview)
- [Why](#why)
  - [Exceptions](#exceptions)
  - [Existing solutions](#existing-solutions)
  - [Where `std::expected` stops](#where-stdexpected-stops)
  - [The same client with plain `std::expected`](#the-same-client-with-plain-stdexpected)
  - [What ryx does](#what-ryx-does)
- [Using ryx in a project](#using-ryx-in-a-project)
- [API at a glance](#api-at-a-glance)
- [Guide](#guide)
  - [Build a chain](#build-a-chain)
  - [Tags](#tags)
  - [Messages](#messages)
  - [Context](#context)
  - [What a failure carries](#what-a-failure-carries)
  - [Write a stage](#write-a-stage)
  - [Run a chain](#run-a-chain)
  - [Match](#match)
  - [Render failures](#render-failures)
  - [Short-circuiting](#short-circuiting)
  - [Put one chain inside another](#put-one-chain-inside-another)
  - [Error propagation](#error-propagation)
  - [Mixing sync and async](#mixing-sync-and-async)
  - [Async match handlers](#async-match-handlers)
  - [Inspect the outcome directly](#inspect-the-outcome-directly)
  - [Wrapping throwing code](#wrapping-throwing-code)
- [Compile-time guarantees](#compile-time-guarantees)
- [How it works](#how-it-works)
  - [A chain is a type](#a-chain-is-a-type)
  - [Tags and exhaustive match](#tags-and-exhaustive-match)
  - [Sync chains](#sync-chains)
  - [Async chains](#async-chains)
  - [Lazy context breadcrumbs](#lazy-context-breadcrumbs)
- [Performance](#performance)
- [Lifetimes and ownership](#lifetimes-and-ownership)
- [Non-goals and limits](#non-goals-and-limits)
- [License](#license)

## Why

I have issues with exceptions. Then I have issues with `std::expected`, which is supposed to fix exceptions.

### Exceptions

Say I'm starting a client. I read a config file, parse it, and open a connection. If the file can't be read, I stop there and tell the caller what happened.

**The signature hides the failures.** `Config load(const Path& path)` tells me what I get on success. To know what to catch, I have to read what it calls. When a dependency starts throwing a new type, the signature stays the same, my existing catches still compile, and the new exception passes straight through them. If it reaches the top of the thread uncaught, the process terminates.

**Every layer touches the failure on the way up.** Say the socket wrapper catches a timeout, logs it and rethrows. The connection code does the same, then startup, the service layer and the request handler. Monitoring sees five reports for one failed request. If the connection code swallows the timeout and returns a default, the request handler never sees a failure. If a layer throws a new exception with its own message and drops the original, I get a report and lose the timeout that explains it. Python, JS and Java have the same problem.

**Throwing costs.** A throw means a handler search and stack unwinding, which runs destructors along the way.

**Coroutines add a boundary.** The operation can fail after the call that created it has returned, and the promise controls where the exception goes. `ryx::task` stores it and rethrows it only on `co_await`. To get the exception into the same exhaustive match as the other failures, I catch it at the operation and return it as a typed error.

### Existing solutions

Google's C++ style guide rules out exceptions. The guide ties that choice to the cost of making existing code exception-safe.

Abseil gives APIs `absl::Status` for an operation's outcome and `absl::StatusOr<T>` when success carries a value. A status carries a common error code and a diagnostic message, a shared format that teams return across API boundaries.

`Boost.Outcome` has `result<T, E>`, which holds a value or a typed error. `BOOST_OUTCOME_TRY` returns the failure from the enclosing function or hands the success value to the next line, which removes the repeated early-return check.

C++23 added a standard answer: `std::expected`.

### Where `std::expected` stops

`std::expected<T, E>` is a standard result type. I can share it across libraries with different error types, and I can read a signature and see that the read function returns an `IoError`.

The trouble starts when steps with different errors go into one workflow. Parse returns a `JsonError`, connect returns a `NetError`, and `and_then` requires the same error type at every step. So startup has to return something like `std::expected<Socket, StartupError>`, which means I define `StartupError`, decide how it holds the causes, and write the conversions. Even when every stage uses a plain enum, the whole workflow needs its own representation.

C++23 has no equivalent of Rust's `?` operator, so I do the conversion by hand at every call: read, check, return early. Seems Go'ish a bit, doesn't it?

The combined error also has to record which operation failed. If parsing and connecting both return `std::errc::invalid_argument`, the code alone doesn't say which input to fix. A diagnostic like "the client was starting up and failed while parsing its configuration" means carrying that context next to the original error as well.

### The same client with plain `std::expected`

The application types and functions behind the opening example:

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

A plain `std::expected` implementation supplies its own operation identifier and combined cause type, and every error check translates the cause at the point of failure:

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

The manual version needs its own error struct, its own operation enum and its own variant. Every call site repeats the early return. The `std::get` at the bottom compiles even when the alternative is wrong, and nothing records what the application was doing when it failed.

### What ryx does

`ryx` makes working with `std::expected` way easier. Way better DX.

The opening example keeps the three application functions untouched. Ryx builds the combined failure type from the tags and checks the match arms against that same set of tags. The chain short-circuits like Rust's `?`, and `.ctx()` records what the application was doing when it failed, the same idea as `anyhow`'s `context`.

Am I brainrotted with Rust? No, this is a problem that needs fixing.

- Steps with different error types chain together with no combined error type.
- Every step gets a compile-time string tag, so failures stay distinguishable when two steps return the same error type.
- Every tagged step can carry a compile-time message.
- `.ctx()` accumulates breadcrumbs describing the larger operation.
- `.match()` is exhaustive over every possible failure, enforced by the compiler.
- Sync and async steps mix in one chain with no manual awaiting.
- Chains nest inside chains and keep every underlying failure type.
- Causes keep their original type, including move-only types.

## Using ryx in a project

Ryx is header-only. Include `<ryx/ryx.hpp>` and compile with a C++23 compiler and standard library.

Point the compiler at the checkout's `include/` directory:

```bash
c++ -std=c++23 -I path/to/ryx/include main.cpp
```

With CMake, add the checkout as a subdirectory and link `ryx::ryx`:

```cmake
add_subdirectory(ryx)
target_link_libraries(my_app PRIVATE ryx::ryx)
```

Ryx depends on nothing beyond the C++ standard library and compiles with `-fno-exceptions -fno-rtti`.

> [!NOTE]
> With exceptions disabled, use explicit failure values (`ryx::err(...)`) everywhere. Exception-enabled code is covered in [wrapping throwing code](#wrapping-throwing-code).

## API at a glance

| API | Purpose |
|---|---|
| `ryx::run<"Tag">(fn)` | Start a chain |
| `.next<"Tag">(fn)` | Append a fallible operation |
| `.next(fn)` | Compose a child chain |
| `.msg<"Text">()` | Attach an optional compile-time error message |
| `.ctx(text)` | Attach diagnostic context |
| `.match(ok, errors...)` | Exhaustively handle the outcome |
| `ryx::on<"Tag">(fn)` | Handle one specific failure |
| `ryx::Result<T, E>` | Typed result, wraps `std::expected` |
| `ryx::task<T>` | Lazy, move-only asynchronous task |
| `ryx::ok(value)` | Successful value |
| `ryx::ok()` | Successful void |
| `ryx::err(cause)` | Failed operation |
| `ryx::Failure<Tag, E, Message>` | The failure a handler receives |

A failure exposes `failure.tag()`, `failure.msg()`, `failure.cause` and `failure.ctx`.

There is no `.resolve()`, `.result()`, `.done()`, `.unwrap()` or `.expect()`. A chain is consumed by assigning it to a `ryx::Result`, by `.match()`, or by `co_await`.

## Guide

### Build a chain

A chain is a value describing a job. Loading a port takes two steps: read the configuration file, then parse the port from its contents. The parser needs the text from the read, so it only runs if the read succeeds.

```cpp
auto config_port_chain(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .next<"ParseFailed">(parse_port)
      .ctx("loading the listen port");
}
```

`ryx::run<"ReadFailed">(...)` sets up the first call. It takes a callable with no arguments, so a lambda captures the path and calls `read_file(path)` when needed. `.next<"ParseFailed">(parse_port)` says what to do with the text if the read succeeds.

Calling `config_port_chain` returns the chain. The read and the parse are both still waiting to run. Creating a chain executes nothing. The returned object describes the operations, and it can be composed further or consumed.

Every successful step passes its value to the next one as an lvalue. A successful `void` step lets the chain continue and the next callable takes no arguments. Value type and error type can change between steps:

```cpp
// read:     expected<string, ReadError>
// parse:    expected<Config, ParseError>
// validate: expected<void, ValidationError>
// connect:  expected<Connection, NetworkError>

auto startup() {
    return ryx::run<"ReadFailed">(read)
        .next<"ParseFailed">(parse)
        .next<"ValidateFailed">(validate)
        .next<"ConnectFailed">(connect);
}
```

Validation returns `void`, so `connect` takes no argument.

### Tags

Tags identify individual fallible operations. You declare them at the call site. They need no enum, class, namespace, registry or prior declaration.

```cpp
auto config() {
    return ryx::run<"ReadFailed">(read)
        .next<"ParseFailed">(parse)
        .next<"ValidateFailed">(validate);
}
```

Tags are compile-time strings encoded into the failure type. Nothing is compared, hashed, looked up or registered at runtime.

A tag matters most when two functions share an error type. If both return `std::errc::invalid_argument`, the code is identical but the right response can differ, and the tag says which operation returned it:

```cpp
ryx::run<"ReadFailed">(read)
    .next<"WriteFailed">(write);
```

Both operations could return `std::expected<T, std::errc>`. The compiler still distinguishes `ReadFailed` from `WriteFailed`.

Ryx attaches the tag to the original error. A parse failure in the opening example has type `ryx::Failure<"ParseFailed", JsonError>`. Its `tag()` returns `"ParseFailed"` and its `cause` is the `JsonError` that `parse_port` returned.

**Tags must be unique across the entire composed chain, nested children included.** Misspelled tags, duplicate tags, unknown match arms and missing match arms are compilation errors.

> [!NOTE]
> The library doesn't provide editor autocomplete for arbitrary string-literal tags. Compile-time validation doesn't depend on the editor.

### Messages

A message is an optional human-readable description attached to one tagged operation. The tag identifies the operation and the message describes its failure.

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

`.msg<"...">()` attaches one optional, non-empty compile-time message to the latest tagged operation.

- Messages are compile-time strings like tags. They take no per-instance storage and no heap allocation.
- The text is available through `failure.msg()`, a static string view. It's empty when no message was attached.
- Each tagged operation accepts at most one message. A second one fails to compile.
- An explicitly empty `.msg<"">()` is rejected.
- A message on an untagged child chain fails to compile. The child's operations carry their own.
- `.ctx()` calls don't reset the message slot.

```cpp
// compiles
ryx::run<"ReadFailed">(read)
    .msg<"Unable to read file">()
    .next<"ParseFailed">(parse)
    .msg<"Invalid file format">();

// does not compile: two messages on one operation
ryx::run<"ReadFailed">(read)
    .msg<"Unable to read file">()
    .msg<"Another message">();
```

An explicitly typed error handler for a stage with a message takes `ryx::Failure<Tag, E, Message>&` or a const reference. Generic `auto&` handlers work with both forms.

### Context

Context describes the larger operation a failure happened in. The tag identifies the failed step and the context says what the program was trying to do. The same read function can be reused across an application and every failure still shows what that call was for.

```cpp
auto config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .ctx("Loading settings")
        .ctx("Starting application");
}
```

Context can hold runtime information, unlike messages:

```cpp
auto config(const std::string& path) {
    return ryx::run<"ReadFailed">([path] {
        return read(path);
    })
        .msg<"Unable to read configuration">()
        .ctx(path)
        .ctx("Starting application");
}
```

- `.ctx(text)` copies the text into owned storage. The original doesn't need to outlive the call.
- A chain takes any number of context strings. A failure carries them in `failure.ctx`, in the order attached. There is no fixed limit, and the stress tests processed more than 4,096 entries.
- Context belongs to the entire chain. Its position between operations doesn't tie it to a stage. If reading fails here, both entries are available:

  ```cpp
  ryx::run<"ReadFailed">(read)
      .ctx("Reading configuration")
      .next<"ParseFailed">(parse)
      .ctx("Starting application");
  ```
- When a child chain fails, the parent's context comes before the child's.
- Context from a successful child never appears in failures from later, unrelated operations.
- A chain that never calls `.ctx()` has no context storage. The first `.ctx()` changes the chain's type.

> [!NOTE]
> Copying a runtime string into the chain can allocate, including when the chain succeeds. Context frames are linked on the stack while the chain runs, and the final `std::vector<std::string>` is built only when a step fails. See [lazy context breadcrumbs](#lazy-context-breadcrumbs).

### What a failure carries

A failure preserves four things:

```cpp
failure.tag()
failure.msg()
failure.cause
failure.ctx
```

For example:

```text
tag:   ReadFailed
msg:   Unable to read configuration
cause: std::errc::permission_denied
ctx:
  - Starting application
  - Loading configuration
```

The type behind it:

```cpp
ryx::Failure<
    "ReadFailed",
    std::errc,
    "Unable to read configuration"
>
```

| Member | Type | Notes |
|---|---|---|
| `tag()` | static string view | Compile-time tag |
| `msg()` | static string view | Compile-time message, empty if none |
| `cause` | the original type | Enum, struct, `std::error_code`, move-only object, `std::exception_ptr`, any suitable error type |
| `ctx` | owned strings | Parent context first, then child |

Ryx doesn't format or emit failures. Presentation belongs to the application. See [render failures](#render-failures).

### Write a stage

A tagged operation returns a fallible outcome. Native C++:

```cpp
std::expected<int, ReadError> read() {
    return 42;
}

std::expected<int, ReadError> read_failing() {
    return std::unexpected(ReadError::PermissionDenied);
}
```

Ryx:

```cpp
ryx::Result<int, ReadError> read() {
    return ryx::ok(42);
}

ryx::Result<int, ReadError> read_failing() {
    return ryx::err(ReadError::PermissionDenied);
}

ryx::Result<void, ReadError> validate() {
    return ryx::ok();
}
```

Async stages return a task:

```cpp
ryx::task<ryx::Result<int, ReadError>> read_async() {
    co_return ryx::ok(42);
}

// native alternative
ryx::task<std::expected<int, ReadError>> read_async_native() {
    co_return 42;
}
```

`ryx::ok` and `ryx::err` are optional sugar that make the two return branches read as success and failure. A function that already returns `std::expected<T, E>` goes straight into the chain, and it can sit next to `ryx::Result<T, E>` stages in the same chain.

| Native C++ | Ryx |
|---|---|
| `std::expected<T, E>` | `ryx::Result<T, E>` |
| `return value;` | `return ryx::ok(value);` |
| `return std::unexpected(error);` | `return ryx::err(error);` |
| `return {};` for successful void | `return ryx::ok();` |

`ryx::Result` stores its outcome in a `std::expected`. `ryx::ok(value)` wraps the value in a success marker that `ryx::Result` accepts. `ryx::err(cause)` returns a `std::unexpected` holding the cause, so it works with either return type.

The same port check both ways:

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

The tag comes from `run<"Tag">` or `next<"Tag">`. `err` takes only the original cause.

Lambdas declare their return type. The `ok` call supplies the value and the return type supplies the error type:

```cpp
auto config = ryx::run<"ReadFailed">(
    []() -> ryx::Result<int, ReadError> {
        return ryx::ok(42);
    }
);
```

> [!IMPORTANT]
> A tagged operation can't return a plain value (`int`, `std::string`, a custom object, `void`). It has to return a supported result type. The table in [match](#match) lists what's accepted where.

### Run a chain

Nothing runs until the chain is consumed.

| To | Do |
|---|---|
| Get the outcome | Assign a synchronous chain to a `ryx::Result` |
| Handle the outcome | Call `.match(...)` |
| Run an async chain | `co_await` it |

Return a chain directly to keep composing it.

```cpp
auto runner = startup();                    // nothing has executed yet

ryx::Result outcome = std::move(runner);    // now it does
```

Synchronous:

```cpp
ryx::Result outcome = startup();
```

Asynchronous:

```cpp
auto outcome = co_await startup_async();
```

Direct match:

```cpp
auto status = startup().match(
    [](auto& value) { return 0; },
    ryx::on<"InitFailed">([](auto& e) { return 1; }),
    ryx::on<"ConnectFailed">([](auto& e) { return 2; }),
    ryx::on<"ServeFailed">([](auto& e) { return 3; })
);
```

A named chain is extended or run with `std::move(chain)`.

An explicit result type spells out the variant:

```cpp
using ConfigPort = ryx::Result<
    int, std::variant<ryx::Failure<"ReadFailed", IoError>,
                      ryx::Failure<"ParseFailed", JsonError>>>;

ConfigPort load_port(std::string_view path)
{
  return config_port_chain(path);
}
```

Class template argument deduction does the same job:

```cpp
ryx::Result port = config_port_chain(path);
```

On success the result holds the port. On failure it holds one tagged failure. Ryx builds that variant from the steps you declared, in their order.

An async chain converts to a lazy `ryx::task<Outcome>` or is awaited directly. A function returning that task type can return the chain itself.

### Match

`.match()` takes a success callback followed by one `ryx::on<"Tag">(fn)` handler per failure tag.

```cpp
int config_status(std::string_view path)
{
  return config_port_chain(path).match(
      [](int) { return 0; },
      ryx::on<"ReadFailed">([](const auto&) { return 1; }),
      ryx::on<"ParseFailed">([](const auto&) { return 2; }));
}
```

- Every possible tag is handled exactly once. Handlers can appear in any order.
- Exactly one handler runs and its return value becomes the result of `.match()`.
- The success handler receives the value as an lvalue, or no argument when the chain succeeds with `void`.
- A failure handler receives the tagged failure as an lvalue and can use its `cause` to pick a return value.
- All handlers return the same output type. An integer from one and a string from another is a compile error. Heterogeneous outputs go through an explicit common `std::variant`.

Handlers can return ordinary C++ values.

Integers:

```cpp
auto status = load_config().match(
    [](auto& config) { return 200; },
    ryx::on<"ReadFailed">([](auto& e) { return 404; }),
    ryx::on<"ParseFailed">([](auto& e) { return 400; })
);
```

Custom objects:

```cpp
auto response = load_config().match(
    [](auto& config) {
        return Response{200, "Success"};
    },
    ryx::on<"ReadFailed">([](auto& e) {
        return Response{404, e.msg()};
    }),
    ryx::on<"ParseFailed">([](auto& e) {
        return Response{400, e.msg()};
    })
);
```

`void`:

```cpp
load_config().match(
    [](auto& config) { display(config); },
    ryx::on<"ReadFailed">([](auto& e) { log(e); }),
    ryx::on<"ParseFailed">([](auto& e) { log(e); })
);
```

A match can also return a `ryx::Result` or `std::expected` when every handler returns that same type.

| Type | Tagged operation | Match handler |
|---|---|---|
| Primitive values | No | Yes |
| Strings | No | Yes |
| Custom objects | No | Yes |
| `void` | No | Yes |
| `std::expected` | Yes | Yes |
| `ryx::Result` | Yes | Yes |
| `task` wrapping a fallible outcome | Yes | Yes |
| `task` wrapping an ordinary value | No | Yes |
| Child chain | Via untagged `.next(fn)` | n/a |

Move-only payloads and causes are supported.

### Render failures

Ryx hands you the failure and leaves presentation to the application. With `std::errc` as the error type:

```cpp
auto report = [](const auto& e) {
    std::println("{} [{}]", e.msg(), e.tag());

    for (const auto& ctx : e.ctx) {
        std::println("  context: {}", ctx);
    }

    std::println("  cause: {}",
        std::make_error_code(e.cause).message());

    return 1;
};
```

One handler across several tags:

```cpp
auto status = load_config().match(
    [](auto& config) { return 0; },
    ryx::on<"ReadFailed">(report),
    ryx::on<"ParseFailed">(report)
);
```

```text
Unable to read configuration [ReadFailed]
  context: Loading configuration
  cause: Permission denied
```

The same data can become an HTTP response, an exit code, a structured log or telemetry.

### Short-circuiting

The first failed operation stops execution.

```cpp
auto startup() {
    return ryx::run<"InitFailed">(init)
        .next(load_config)
        .next<"ConnectFailed">(connect)
        .next<"ServeFailed">(serve);
}
```

When configuration parsing fails:

```text
init()       executed successfully
read()       executed successfully
parse()      failed
connect()    skipped
serve()      skipped
```

Only the `ParseFailed` handler runs. Later callbacks are never invoked and later async operations are never started.

```mermaid
flowchart LR
    A(["execute"]) --> B["init"] --> B1{"ok?"}
    B1 -->|"yes"| C["read"] --> C1{"ok?"}
    C1 -->|"yes"| D["parse"] --> D1{"ok?"}
    D1 -->|"yes"| E["connect"] --> E1{"ok?"}
    E1 -->|"yes"| OK(["success handler"])
    B1 -->|"no"| H1(["on InitFailed"])
    C1 -->|"no"| H2(["on ReadFailed"])
    D1 -->|"no"| H3(["on ParseFailed"])
    E1 -->|"no"| H4(["on ConnectFailed"])
```

This is automatic early return across the whole composed chain.

Completed operations aren't rolled back. RAII handles destruction and cleanup.

### Put one chain inside another

Composition puts reusable chains inside other chains. Say the caller has a `find_config_path` function returning `std::expected<std::string, std::errc>`. It finds the path, then runs the chain we already wrote.

```cpp
auto configured_port_chain()
{
  return ryx::run<"ConfigPathFailed">(find_config_path)
      .next(config_port_chain)
      .ctx("starting client");
}
```

`.next(fn)` without a tag takes a function that returns a child chain. A child chain needs no tag because its operations already declare theirs. Ordinary fallible functions always need one:

```cpp
.next(load_config)               // child chain, no tag
.next<"ConnectFailed">(connect)  // ordinary function, tag required
```

The parent finds the path and passes it to `config_port_chain`. The child runs as part of the parent and returns the parsed port. If finding the path fails, the child never starts. If the child fails, the parent carries that failure to the end.

The composed chain can fail with `"ConfigPathFailed"`, `"ReadFailed"` or `"ParseFailed"`, and the caller handles all of them in one match.

```cpp
auto load_config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .next<"ParseFailed">(parse)
        .msg<"Invalid configuration format">()
        .ctx("Loading configuration");
}

auto startup() {
    return ryx::run<"InitFailed">(init)
        .next(load_config)
        .next<"ConnectFailed">(connect)
        .ctx("Starting server");
}
```

This assumes `init` returns a successful `void`. Otherwise `load_config` has to accept the value `init` produces.

The effective execution sequence:

```text
InitFailed
    ReadFailed
    ParseFailed
ConnectFailed
```

One exhaustive match covers the whole thing:

```cpp
auto status = startup().match(
    [](auto& connection) { return 0; },

    ryx::on<"InitFailed">([](auto& e) { return 1; }),
    ryx::on<"ReadFailed">([](auto& e) { return 2; }),
    ryx::on<"ParseFailed">([](auto& e) { return 3; }),
    ryx::on<"ConnectFailed">([](auto& e) { return 4; })
);
```

Nested chains stay typed structures internally. Their execution and failure contracts compose into one operation with no intermediate result materialization and no intermediate error handlers.

Ryx sets no nesting limit. Compiler template limits, compile time and available resources apply to extremely deep chains.

Every underlying operation keeps its failure identity, and the final caller receives the complete typed error contract:

```cpp
auto deploy() {
    return ryx::run<"InitFailed">(initialize)
        .next(load_config)
        .next(authenticate)
        .next<"DeployFailed">(deploy_async)
        .msg<"Deployment failed">()
        .ctx("Deploying service");
}
```

### Error propagation

Failures propagate through nested chains.

```cpp
auto read_config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .ctx("Reading settings");
}

auto setup() {
    return ryx::run<"InitFailed">(init)
        .next(read_config)
        .next<"ParseFailed">(parse)
        .ctx("Initializing application");
}

auto startup() {
    return ryx::run<"BootFailed">(boot)
        .next(setup)
        .next<"ConnectFailed">(connect)
        .ctx("Starting server");
}
```

With the init operations returning `void`, a failure from `read()` propagates through all three chains and the application can render it as:

```text
Unable to read configuration [ReadFailed]
  context: Starting server
  context: Initializing application
  context: Reading settings
  cause: Permission denied
```

The original tag, message and cause survive. Parent context precedes child context. The outermost chain handles the failure once. Propagation and composition behave the same in sync and async chains.

> [!NOTE]
> An exception escaping an operation isn't converted into a tagged failure. It propagates through normal C++ exception mechanisms. See [wrapping throwing code](#wrapping-throwing-code).

### Mixing sync and async

A coroutine stage returns `ryx::task<ryx::Result<T, E>>` or `ryx::task<std::expected<T, E>>`.

```cpp
auto fetch_user() {
    return ryx::run<"TokenFailed">(read_token)
        .next<"FetchFailed">(fetch_user_async)
        .msg<"Unable to fetch user">()
        .next<"ParseFailed">(parse_user)
        .ctx("Loading user");
}
```

The first and third operations are synchronous and the second is asynchronous. Ryx detects that and makes the whole chain asynchronous:

```cpp
auto outcome = co_await fetch_user();
```

Individual stages are never awaited by hand.

- An async stage or async child promotes the entire chain. Awaiting the chain or its match task starts the work, including the synchronous prefix. Execution stays sequential.
- `co_await chain` produces the same typed `Result` a synchronous chain converts to. A named chain is awaited with `co_await std::move(chain)`.
- Nested async chains work the same way:

```cpp
auto startup() {
    return ryx::run<"InitFailed">(init)
        .next(fetch_user)
        .next<"SaveFailed">(save_user_async)
        .ctx("Starting application");
}
```

With init producing `void`, the sequence is:

```text
init()
read_token()
await fetch_user_async()
parse_user()
await save_user_async()
```

When fetching fails, parsing and saving never execute:

```text
Unable to fetch user [FetchFailed]
  context: Starting application
  context: Loading user
  cause: Connection timed out
```

Ryx runs the composed async pipeline in one executor coroutine, alongside your own coroutines. It has no internal scheduler, no worker pool and no automatic parallelism.

Sync and async parts in one chain, with an async handler on the match:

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

This coroutine completes immediately. A stage waiting on I/O awaits an object provided by the application or its I/O library.

Tasks are move-only and consumable once. A named task is awaited with `co_await std::move(pending)`.

### Async match handlers

Match handlers can be async independently of the chain's stages:

```cpp
auto status = co_await load_config().match(
    [](auto& config) {
        return 200;
    },

    ryx::on<"ReadFailed">(
        [](auto& e) -> ryx::task<int> {
            co_await report_error(e);
            co_return 404;
        }
    ),

    ryx::on<"ParseFailed">([](auto& e) {
        return 400;
    })
);
```

- An async `.match()` returns a `ryx::task<R>`.
- Each handler returns `R` or `ryx::task<R>`. Sync and async handlers share the same underlying output type.
- A single task-returning handler turns the whole match into a lazy task, even when every stage and the selected handler are synchronous.
- Intermediate values and failures stay alive across suspension until their consumers finish.

### Inspect the outcome directly

Matching is optional.

```cpp
ryx::Result outcome = load_config();

if (outcome) {
    use(*outcome);
}
else {
    std::visit([](const auto& failure) {
        report(failure);
    }, outcome.error());
}
```

The error type is a `std::variant` of every possible tagged failure. For the config chain, conceptually:

```cpp
using ConfigOutcome = ryx::Result<
    Config,
    std::variant<
        ryx::Failure<
            "ReadFailed",
            ReadError,
            "Unable to read configuration"
        >,
        ryx::Failure<
            "ParseFailed",
            ParseError,
            "Invalid configuration format"
        >
    >
>;
```

The compiler builds this type. Direct `.match()` dispatches failures without constructing the combined variant.

### Wrapping throwing code

Catch the specific exception at the call site and return `ryx::err(std::current_exception())` from a stage whose error type is `std::exception_ptr`. The pointer preserves the original exception and its nested causes.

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

The `try` and `catch` handle the exception and the return helpers spell out the two branches. With a `std::expected<std::uintmax_t, std::exception_ptr>` return type, the same callback returns `std::filesystem::file_size(path)` on success and `std::unexpected(std::current_exception())` in the catch.

For an async call, put the `co_await` inside the `try` block and `co_return` the result.

- An exception escaping a stage or match handler propagates out of the synchronous terminal call, or is rethrown when its task is awaited.
- Ryx never converts an escaped exception into a tagged failure.
- Code compiled with exceptions disabled uses explicit failure values.

An application rendering a failed invoice query wrapped this way: the tagged operation supplies the message, the chain supplies its context, and the captured exception supplies the nested cause messages. The failed query skips publication.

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

## Compile-time guarantees

| Mistake | Result |
|---|---|
| Misspelled tag in `.match()` | Compile error |
| Missing `ryx::on<"Tag">` arm | Compile error |
| Arm for a tag not in the chain | Compile error |
| Same tag handled twice | Compile error |
| Duplicate tag in the chain, nested chains included | Compile error |
| Two `.msg<>()` on one operation | Compile error |
| Empty `.msg<"">()` | Compile error |
| `.msg<>()` on an untagged child chain | Compile error |
| Match handlers returning different types | Compile error |
| Plain value returned from a tagged operation | Compile error |

## How it works

A pipeline is a static tree of types. The compiler knows the stage sequence, the return types and whether each stage is sync or async before the program runs, so ryx lays out all memory in advance and compiles the abstraction away. There are no virtual functions and no `std::function`.

Names in this section are internal.

### A chain is a type

```cpp
auto chain = ryx::run<"A">(first)
    .next<"B">(second)
    .next<"C">(third);
```

This doesn't push lambdas into a `std::vector`. It nests structs inside structs. Nothing has executed, and the compiler builds a type approximately like this:

```cpp
Chain<
  Stage<
    Stage<
      Stage<Start, Tagged<"A", First>>,
      Tagged<"B", Second>
    >,
    Tagged<"C", Third>
  >
>
```

Each `Stage` stores the previous stage and its own callable. The chain's type also records the final successful value type, every possible failure type, and whether any stage is async.

Execution starts when you call `.match()`, assign a synchronous chain to a `ryx::Result`, or `co_await` an async chain.

Every `Stage`, `Tagged` operation and `Arm` marks its callable and its empty states (`Start`, `Empty`) with `[[no_unique_address]]`. With stateless lambdas or function pointers, a five-stage chain object takes 1 byte on the stack, the size of an empty struct. A chain stores its callables by value, and every `.next()` is a direct, inlineable template call.

### Tags and exhaustive match

`FixedString<N>` uses C++20/23 non-type template parameters, so string literals like `"ParseFailed"` become part of the C++ type system. That makes tags and messages free at runtime.

`Tags<Entries...>` enforces uniqueness through multiple inheritance. A `TagSet` inherits from a `TagKey<Tag>` per entry, and inheriting the same base twice is ill-formed, so a repeated tag fails at compile time across the whole chain, nested children included.

`.match(ok_handler, ryx::on<"tag1">(...), ...)` checks coverage with `Tags::COVERS<Arms...>`. It verifies through pointer convertibility that the arms are an exact one-to-one cover of every failure tag the chain can produce, and that every branch returns the same type.

### Sync chains

When no stage returns a `ryx::task<T>`, `Chain::ASYNC` is `false` at compile time. Converting to a `Result` or calling `.match()` then runs `Stage::sync`:

1. It walks from `I = 0` to `COUNT` with compile-time recursion (`sync<R, I + 1>`).
2. Each step evaluates `auto outcome = _invoke(op.fn, input)`.
3. An error outcome immediately calls `route.error(failure)` and unwinds, skipping all remaining stages.

Every call is a static template instantiation. At `-O2`/`-O3` on GCC and Clang, the compiler inlines the whole pipeline into a flat sequence of `if (!res) goto error;` jumps, identical to handwritten C++.

### Async chains

When any stage or match handler returns a `ryx::task<T>`, the chain promotes to `ASYNC = true`. It becomes `co_await`-able and runs inside `AsyncExecutor::run`, where a C++17 fold expression short-circuits on the first failure:

```cpp
((co_await StepAwaiter<Run, I>{run} && ...))
```

A nested sub-pipeline (`.next(sub_chain_fn)`) doesn't get its own coroutine. `Execution<Plan, Error>` flattens the whole pipeline tree, children included, into one contiguous struct, with steps as `StepRef`s indexed at compile time through `locate<I>()`.

`Held<T>` manages aligned raw storage (`std::byte`) with placement-new, so immovable awaiters and `std::expected` values live inside the one outer coroutine frame.

The composed pipeline costs one executor coroutine, plus your own coroutines.

### Lazy context breadcrumbs

Libraries that format or copy error context at every layer pay for it on the success path. Ryx pays only when a step fails (`context.hpp`):

- A chain that never calls `.ctx()` stores nothing. `Chain<Pipeline, false>` replaces its `std::vector<std::string> _ctx` with `Empty` (`[[no_unique_address]]`).
- Entering a nested sub-chain doesn't merge vectors. It creates a stack-allocated `Context{frames, parent_ptr}` node pointing at the outer chain's `Context`. While the pipeline succeeds, these pointers pass down the stack as a singly linked list.
- When a step returns an error, `_collect_context()` walks the parent pointers and builds the `std::vector<std::string>` inside `Failure<Tag, E, Message>`.
- If only one scope had context frames, `_collect_context()` moves that vector directly (`return std::move(*only)`) and copies no strings.

## Performance

- Sync chains compile to the same flat branch sequence as handwritten propagation at `-O2`/`-O3` on GCC and Clang.
- Tags and static messages cost no runtime comparison, hashing, registration or per-instance storage.
- Stateless stages take no storage.
- A chain with no context has no context vector.
- Sync chains allocate no executor frames.
- An async chain runs in a single executor coroutine.
- Nested chains compose without intermediate result materialization or intermediate error handlers.

`just bench` reports timing, allocations and object sizes. The [benchmark commands](benchmarks/README.md) cover the workload matrix and footprint probe.

## Lifetimes and ownership

A chain is lazy and stores its callables by value.

- Anything a callable captures by reference has to stay alive until execution finishes.
- Intermediate results stay alive through the final handler, across async suspension included.
- A `std::string_view` pointing into an intermediate result should become an owned `std::string` before the chain finishes, so the caller can use it afterwards.
- `.ctx(text)` copies the text. The original doesn't need to outlive the call.
- Tasks are move-only and consumable once. Use `co_await std::move(pending)`.
- A named chain is consumed with `std::move(chain)`.
- Operations completed before a failure aren't rolled back. Use RAII.

## License

Apache-2.0