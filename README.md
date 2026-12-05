# ryx

A header only error handling library for C++23 built on `std::expected`. If you know Rust, `next` is propagation `?`, `ctx` works like `anyhow` context, and `match` gives you **exhaustive** matching that can return **any type** without exceptions, RTTI, or manual boilerplate enums/classes.

It's built directly on `std::expected` (I'll explain below my issues with it), so your existing functions can keep returning standard `expected<T, E>`, so you keep using `.transform()`, `.and_then()`, `.or_else()`, `.transform_error()`, `.value()`, etc anywhere in the codebase:

```cpp
// The first stage returns std::expected<std::string, DbError>. The second receives the email string.
return ryx::run<"UserLookupFailed">([] {
  return find_user(42).transform([](const User& user) {
    return user.email;
  });
})
.next<"EmailFailed">(send_email);
```

When you plug those functions into a workflow,  chains step with different error types into one lazy pipeline with distinct error types.

The first failure short-circuits everything after it and arrives tagged (i.e: `<"NetworkFailedDatabaseRead">`) with the exact step that produced it. 

It builds the combined error union automatically at compile time and forces you to **handle every single failure** tag when you consume the chain. `.match()` forces you to handle the success payload and every single tag from every nested layer in one place. If a teammate adds a new fallible step three layers deep, every caller's `.match()` stops compiling until that new failure mode is explicitly handled.

Tags are unique ad-hoc error types created on demand, so you **never have to write boilerplate enums/classes or throw exceptions.** Each tag is unique, so each error is unique, regardless of nesting.

Nothing executes when you chain .next() calls, the compiler just nests template structs (Stage<Stage<Start, Op1>, Op2>).

Every step takes the previous step's success value, returns a `std::expected<T, E>` (or `ryx::Result<T, E>`), and gets a compile-time string tag (<"ReadFailed">). 

For example:

```cpp
// existing functions using plain std::expected (each keeps its own error type)
std::expected<ValidOrder, ValidationError> validate_order(const OrderReq& req);
std::expected<Token, AuthError>          verify_oauth(std::string_view header);
ryx::task<std::expected<User, DbError>>  load_user(const Token& token);
std::expected<Receipt, OrderError>       execute_order(const User& user, const OrderReq& req);

auto authenticate(std::string_view header) {
    return ryx::run<"OAuthInvalid">([header] { return verify_oauth(header); })
        .msg<"OAuth token rejected">() // this message is for the user
        .next<"UserLoadFailed">(load_user) // receives Token, auto-promotes chain to async
        .ctx("authenticating user"); // this is for devs (accepts anything, not just text)
}

ryx::task<int> handle_order(OrderReq req) {
    // lazy pipeline: nothing runs until co_await
    auto pipeline = ryx::run<"InvalidOrder">([&req] { return validate_order(req); })
        .next([](const ValidOrder& order) { return authenticate(order.auth_header); }) // you can nest chains
        .next<"ExecuteFailed">([&req](const User& user) { return execute_order(user, req); })
        .ctx("placing order");

    // exhaustive match across parent and nested chains, adding a step later fails the build until handled
    co_return co_await std::move(pipeline).match(
        [](const Receipt&) { return 200; },
        ryx::on<"InvalidOrder">([](const auto&) { return 400; }),
        ryx::on<"OAuthInvalid">([](const auto&) { return 401; }),
        ryx::on<"UserLoadFailed">([](const auto&) { return 503; }),
        ryx::on<"ExecuteFailed">([](const auto& err) {
            // err.cause is OrderError, err.msg() is compile-time, err.ctx has {"placing order", ...}
            return err.cause == OrderError::insufficient_funds ? 402 : 422;
        })
    );
}
```

Every chain **preserves the full causal trace regardless of nesting depth**, complete with **context breadcrumbs.**

Only when a step actually fails does the lib walk those pointers and allocate a `std::vector<std::string>` trace, so they're free till something goes south.

**Matching** is checked at **compile time:** a missing arm, misspelled tag, or duplicates fails the build. Sync functions and coroutines compose in the same chain seamlessly, meaning **sync upgrades on async auto if any link in the chain is async.**

The chain compiles down to flat conditional jumps (`if (!res) goto error;`) with zero allocations and 1-byte stack footprint. If any step or match arm returns a `ryx::task<T>`, the entire chain promotes into a single flattened coroutine frame.

Extremely, and I mean extremely high perf. Almost no overhead, bare metal (single digit nanoseconds): 

A full trading workflow (decode a binary quote, validate it, update the order book, and run a risk check) executes in `24.04 ns` per event (`41.59 million` events per second on a single thread), adding just **`1.81 ns` of overhead over hand-written `std::expected`.**

I'll break down below how this perf is achieved, going more into how the library works under the hood.

## Overview

In practice, a client startup workflow looks like this:

```cpp
#include <ryx/ryx.hpp>

#include <string_view>

auto client_chain(std::string_view path)
{
  // each step keeps its own error type and gets a tag
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .next<"ParseFailed">(parse_port)      // skipped if the read failed (short-circuits)
      .next<"ConnectFailed">(connect_port)  // skipped if the parse failed
      .ctx("starting client");              // attached to whatever fails
}

int client_status(std::string_view path)
{
  return client_chain(path).match(
      [](Socket&) { return 0; },
      // exhaustive: a missing arm, a misspelled tag or an extra arm is a compile error
      ryx::on<"ReadFailed">([](const auto& failure) {
        // failure.cause is the original IoError, not a wrapper (no catch, throw bubbling issues)
        return failure.cause == IoError::permission_denied ? 2 : 1;
      }),
      ryx::on<"ParseFailed">([](const auto&) { return 3; }),
      ryx::on<"ConnectFailed">([](const auto&) { return 4; }));
}
```

`read_file`, `parse_port` and `connect_port` are ordinary `std::expected` functions, each with its own error type (`IoError`, `JsonError`, `NetError`). Nothing else to write.

The same client with plain `std::expected`:

```cpp
// you write this: std::expected::and_then needs the same error type at every step,
// so the workflow needs its own error type, an enum for which step failed, and a variant of causes
struct StartupError
{
  enum class Operation { read, parse, connect };

  Operation operation;
  std::variant<IoError, JsonError, NetError> cause;
};

std::expected<Socket, StartupError> connect_client(std::string_view path)
{
  using Operation = StartupError::Operation;

  // C++23 has no `?`: every call is a check, a conversion and an early return
  auto text = read_file(path);
  if (!text) return std::unexpected(StartupError{Operation::read, text.error()});

  auto port = parse_port(*text);
  if (!port) return std::unexpected(StartupError{Operation::parse, port.error()});

  auto socket = connect_port(*port);
  if (!socket) return std::unexpected(StartupError{Operation::connect, socket.error()});

  return std::move(*socket);
}

int client_status(std::string_view path)
{
  auto result = connect_client(path);
  if (result) return 0;

  const auto& failure = result.error();
  switch (failure.operation) {
  case StartupError::Operation::read:
    // std::get compiles even if the alternative is wrong, and fails at runtime
    return std::get<IoError>(failure.cause) == IoError::permission_denied ? 2 : 1;
  case StartupError::Operation::parse:   return 3;
  case StartupError::Operation::connect: return 4;
  }
  // nothing here records what the application was doing when it failed
  std::unreachable();
}
```

And with exceptions:

```cpp
int client_status(std::string_view path)
{
  try {
    auto text = read_file(path);     // throws what? the signature doesn't say
    auto port = parse_port(text);    // a dependency can start throwing a new type tomorrow
    connect_port(port);              // no catch below will complain about it
    return 0;
  } catch (const std::exception& e) {
    // which step failed? what was the cause? what was the application doing?
    // every layer that logs and rethrows adds another report of the same failure
    // a new exception type that nobody catches terminates the process
    return 1;
  }
}
```

Catching specific types works until a dependency throws a new one.

**Tags.** `<"ReadFailed">` is a tag. It names the step that can fail and is written inline, so it needs no class, enum or declaration. Two steps can return the same error type and the tag still tells you which one failed. Rust makes you declare an error enum and write a `map_err` at every call to get exhaustive matching. Ryx needs neither, and the compiler builds the failure type from your tags.

**Exhaustive.** `.match()` takes a success handler and one `ryx::on<"Tag">` handler for every tag in the chain, nested chains included, in any order. A tag with no handler, a handler for a tag that isn't in the chain (a typo included) and a tag declared twice are compile errors. Adding a step to a chain later breaks every match over it at compile time until the new failure is handled.

I have problems with exceptions and with `std::expected`, and I break both down in [Why I made this](#why-i-made-this). That's my thesis on error handling. Read it.

## Table of contents

- [Overview](#overview)
- [Why I made this](#why-i-made-this)
  - [Exceptions](#exceptions)
  - [Existing approaches](#existing-approaches)
  - [std::expected](#stdexpected)
- [Installation](#installation)
- [API at a glance](#api-at-a-glance)
  - [Rust equivalents](#rust-equivalents)
  - [What can I return from a stage?](#what-can-i-return-from-a-stage)
  - [Inline callbacks and functions](#inline-callbacks-and-functions)
  - [Void stages](#void-stages)
  - [The meaning of success](#the-meaning-of-success)
  - [Laziness and evaluation order](#laziness-and-evaluation-order)
  - [Branching inside a workflow](#branching-inside-a-workflow)
- [Working with std::expected](#working-with-stdexpected)
  - [Native expected](#native-expected)
  - [ryx::Result](#ryxresult)
  - [Access and fallback semantics](#access-and-fallback-semantics)
  - [transform](#transform)
  - [transform_error](#transform_error)
  - [and_then](#and_then)
  - [or_else](#or_else)
  - [Reference categories and move-only values](#reference-categories-and-move-only-values)
  - [Interoperating at application boundaries](#interoperating-at-application-boundaries)
- [Tags, messages and context](#tags-messages-and-context)
  - [Tags](#tags)
  - [Messages](#messages)
  - [Context](#context)
  - [Rendering a failure](#rendering-a-failure)
  - [Typed causes and causal chains](#typed-causes-and-causal-chains)
  - [Context and cause describe different things](#context-and-cause-describe-different-things)
  - [Choosing what to report](#choosing-what-to-report)
  - [Explicit recovery at the boundary](#explicit-recovery-at-the-boundary)
  - [Exhaustive handler design](#exhaustive-handler-design)
- [Composition and propagation](#composition-and-propagation)
- [Sync and async](#sync-and-async)
- [Consuming a chain](#consuming-a-chain)
  - [Direct matching](#direct-matching)
  - [Retaining the outcome](#retaining-the-outcome)
- [Wrapping throwing code](#wrapping-throwing-code)
- [Ownership and lifetimes](#ownership-and-lifetimes)
  - [Borrowing from an earlier result](#borrowing-from-an-earlier-result)
  - [Moving values through stages](#moving-values-through-stages)
  - [Cancellation and destruction](#cancellation-and-destruction)
  - [Captures and asynchronous creation](#captures-and-asynchronous-creation)
- [Design boundaries](#design-boundaries)
- [Compile-time guarantees](#compile-time-guarantees)
- [How it works](#how-it-works)
  - [Source layout](#source-layout)
  - [What exactly happens when I call run and next?](#what-exactly-happens-when-i-call-run-and-next)
  - [Empty objects and object layout](#empty-objects-and-object-layout)
  - [FixedString and failure layout](#fixedstring-and-failure-layout)
  - [How the compiler checks uniqueness](#how-the-compiler-checks-uniqueness)
  - [Exact match coverage](#exact-match-coverage)
  - [Executing a synchronous chain](#executing-a-synchronous-chain)
  - [Nested synchronous execution](#nested-synchronous-execution)
  - [Direct matching versus materializing](#direct-matching-versus-materializing)
  - [Why group synchronous operations in an async chain?](#why-group-synchronous-operations-in-an-async-chain)
  - [Flattening nested asynchronous chains](#flattening-nested-asynchronous-chains)
  - [Failure arguments and asynchronous terminals](#failure-arguments-and-asynchronous-terminals)
  - [In-place storage and immovable intermediate values](#in-place-storage-and-immovable-intermediate-values)
  - [Conditional frame retention](#conditional-frame-retention)
  - [The task type](#the-task-type)
  - [Promise output storage](#promise-output-storage)
  - [Constructing a terminal result directly](#constructing-a-terminal-result-directly)
  - [Result wrapper layout](#result-wrapper-layout)
  - [Context collection algorithm](#context-collection-algorithm)
  - [Exception-enabled and exception-disabled builds](#exception-enabled-and-exception-disabled-builds)
- [Tests](#tests)
  - [Chain behavior](#chain-behavior)
  - [Failure metadata and propagation](#failure-metadata-and-propagation)
  - [Lifetime and cancellation](#lifetime-and-cancellation)
  - [Outcome and payload tests](#outcome-and-payload-tests)
  - [Result wrapper tests](#result-wrapper-tests)
  - [Task tests](#task-tests)
  - [Compile-time rejection tests](#compile-time-rejection-tests)
  - [Test harness](#test-harness)
  - [Integration tests](#integration-tests)
- [Performance](#performance)
  - [Trading](#trading)
  - [Payments](#payments)
  - [Simulated service latency](#simulated-service-latency)
  - [Reading the numbers](#reading-the-numbers)
  - [What is actually being measured?](#what-is-actually-being-measured)
  - [Absolute and relative overhead](#absolute-and-relative-overhead)
  - [Translating the numbers into CPU budget](#translating-the-numbers-into-cpu-budget)
  - [Batch latency versus individual latency](#batch-latency-versus-individual-latency)
  - [Why direct match can cost less than a materialized result](#why-direct-match-can-cost-less-than-a-materialized-result)
  - [Coroutine allocations](#coroutine-allocations)
  - [Service delay experiment](#service-delay-experiment)
  - [What contributes to the remaining overhead?](#what-contributes-to-the-remaining-overhead)
  - [Inspecting optimized machine code](#inspecting-optimized-machine-code)
  - [Object layout experiment](#object-layout-experiment)

## Why I made this

### Exceptions

I want to look at a function's signature and know what can go wrong. I want to know exactly where a failure came from, keep its original cause and handle it once where I can actually decide what to do about it.

With exceptions, `Config load(const Path& path)` tells me what I get on success. To find out what I need to catch, I have to inspect the implementation and its dependencies. A dependency can introduce a new exception type without changing the function's signature. Every caller still compiles.

Consider a database query failing because of a network timeout. The database wrapper catches it, logs it and rethrows. The repository does the same, followed by the service and the request handler. I now have four reports for one failure. If any layer replaces the exception without preserving the original, I lose the reason the query failed.

I would rather propagate that failure through all four layers, attach the context of each layer and let the request handler produce a single structured report. The original cause should remain available to the code handling it.

There is also the cost of throwing: finding a handler and unwinding the stack. For expected failures such as invalid input, rejected orders, unavailable resources or insufficient funds, I want ordinary control flow and typed return values.

### Existing approaches

There are already several good approaches to explicit error handling in C++.

Abseil's `Status` and `StatusOr<T>` establish a common status representation for APIs. That's useful when a system wants a shared error vocabulary across components.

Boost.Outcome provides typed results and TRY macros for propagating failures without writing an explicit check and early return at every step.

Plain expected also gives me a solid value/error representation without relying on a separate library.

I wanted to retain the standard result types of the individual operations and derive a new, exhaustive failure contract for each composed workflow. The composition boundary, including the origin of each failure and its active diagnostic context, is the part ryx addresses.

### std::expected

C++23 finally gives me a standard way to return those values.

```cpp
std::expected<Config, JsonError> parse_config(std::string_view text);
```

The signature tells me what error to expect. I get standard operations to transform a value, recover from a failure or compose another expected.

My problem starts at composition. If reading the file returns `IoError`, parsing it returns `JsonError`, and connecting returns `NetError`, I have to invent a `StartupError` type, decide how to distinguish its alternatives and translate every error into it.

Every workflow that combines those functions needs to solve the same problem. Every parent workflow that calls it has to decide how to represent its failures, too.

Even if all the functions return `std::error_code`, the operation matters. A permission error while opening configuration and a permission error while writing a credential should be handled differently.

I wanted to keep `std::expected` as the result type of individual functions and have the compiler derive the workflow's failure contract directly from the calls that make up the workflow.

That's why ryx exists.

## Installation

Header-only, with no external dependencies. Requires a C++23 compiler and standard library supporting coroutines, explicit object parameters and the monadic operations of `std::expected`.

```cpp
#include <ryx/ryx.hpp>
```

Add the checkout's `include/` directory to your include path, or link the CMake interface target:

```cmake
add_subdirectory(ryx)
target_link_libraries(my_app PRIVATE ryx::ryx)
```

Supports both exception-enabled builds and `-fno-exceptions -fno-rtti`.

## API at a glance

| API | Purpose |
|---|---|
| `ryx::run<"Tag">(fn)` | Start a chain with a fallible operation. |
| `.next<"Tag">(fn)` | Pass the previous success value into another fallible operation. |
| `.next(fn)` | Compose another chain, merging its failure contract. |
| `.msg<"Text">()` | Attach a compile-time message to the latest tagged operation. |
| `.ctx(text)` | Attach context to the whole chain. |
| `.match(ok, errors...)` | Execute and exhaustively handle the outcome. |
| `ryx::on<"Tag">(fn)` | Handle the failure associated with a tag. |
| `ryx::Result<T, E>` | An expected-backed result type. |
| `ryx::task<T>` | A lazy, move-only coroutine task. |
| `ryx::ok(value)`, `ryx::ok()` | Return a successful value or successful void in a ryx result. |
| `ryx::err(cause)` | Return an error as `std::unexpected`. |

The first callable takes no arguments. Subsequent callables receive the previous success value as an lvalue. If the previous operation succeeds with `void`, the next callable takes no arguments.

A tagged operation must return `std::expected<T, E>`, `ryx::Result<T, E>`, or a `ryx::task` wrapping either. An untagged `.next(fn)` requires a callable returning a child chain.


### Rust equivalents

I use Rust's terminology because it explains several of the design choices fairly well.

| Rust | ryx | Difference |
|---|---|---|
| `Result<T, E>` | `std::expected<T, E>` or `ryx::Result<T, E>` | Both C++ result types are accepted by stages. |
| `Ok(value)` | `ryx::ok(value)` | Returns a success marker accepted by the ryx wrapper. |
| `Err(error)` | `ryx::err(error)` | Returns a native `std::unexpected`. |
| `?` | `.next<"Tag">(fn)` | The entire chain is lazy; Rust's operator runs at its expression. |
| `map` | `.transform(fn)` | Operates on an already materialized result. |
| `map_err` | `.transform_error(fn)` | Changes the actual error type. |
| `and_then` | `.and_then(fn)` | On a result, the error type remains the same. |
| `or_else` | `.or_else(fn)` | The value type remains the same. |
| Error enum | Tags and generated failure variant | The chain derives the union from its stages. |
| `anyhow::Context` | `.ctx(text)` | Owned text identifying the active workflow scopes. |
| `match` | `.match(ok, ryx::on<"Tag">(...), ...)` | Compile-time coverage of declared failure tags. |
| `async fn` | `ryx::task<T>` | Lazy, owning C++ coroutine task. |
| `.await` | `co_await` | The entire pipeline becomes awaitable when necessary. |

The propagation analogy is useful, although `next` isn't a language-level operator capable of returning from the enclosing C++ function. It builds another operation into the chain's type. A terminal consumes that chain and executes the operations in order.

### What can I return from a stage?

A stage's return type describes its success payload and its possible cause.

| Stage return type | Allowed | Next callback receives |
|---|:---:|---|
| `std::expected<int, E>` | Yes | `int&` |
| `ryx::Result<std::string, E>` | Yes | `std::string&` |
| `std::expected<void, E>` | Yes | No arguments |
| `ryx::Result<void, E>` | Yes | No arguments |
| `ryx::task<std::expected<T, E>>` | Yes | `T&` after awaiting |
| `ryx::task<ryx::Result<T, E>>` | Yes | `T&` after awaiting |
| Child chain | Untagged `next` | Child's final success value |
| Plain `T` | No | A fallible result is required |
| Plain `void` | No | Use a successful void result |
| `std::unexpected<E>` alone | No | Declare the complete result return type |
| `ryx::task<T>` with plain `T` | No | Valid for match handlers, not tagged stages |

For a standalone, successful transformation I can use the expected type directly:

```cpp
auto workflow = ryx::run<"DecodeFailed">(decode)
    .next<"TransformFailed">([](const Decoded& value)
        -> std::expected<Normalized, TransformError> {
      return normalize(value);
    });
```

If the transformation is truly infallible, I can perform it in the preceding operation's `.transform()` rather than inventing a failure tag for something that cannot fail:

```cpp
auto workflow = ryx::run<"DecodeFailed">([] {
      return decode().transform(normalize);
    })
    .next<"PublishFailed">(publish);
```

That chain can fail at decoding or publication, and its exhaustive match contains those two arms.

### Inline callbacks and functions

A function object, function pointer, lambda or compatible pointer to a member can serve as an operation. The callable is stored by value and invoked as an lvalue.

```cpp
auto plan = ryx::run<"ReadFailed">([path] {
      return read_file(path);
    })
    .next<"ParseFailed">(parse_port);
```

The first stage takes no argument, so I capture any inputs required to call the function. After the first stage, the previous result's value becomes the input.

If my operation needs two inputs, I capture the additional one:

```cpp
auto plan = ryx::run<"ReadFailed">([path] {
      return read_file(path);
    })
    .next<"ParseFailed">([format](std::string& text) {
      return parse_config(text, format);
    });
```

A stage can mutate its input, extract data or move the payload into its returned result. These are ordinary C++ parameter and lifetime rules.

```cpp
auto plan = ryx::run<"AcquireFailed">(acquire_buffer)
    .next<"WriteFailed">([](std::unique_ptr<Buffer>& owner) {
      return write(std::move(owner));
    });
```

Moving the owner transfers it to the receiving function. The chain won't duplicate the buffer's ownership. If ownership must persist into the next stage, that operation must return it or an object holding it.

### Void stages

A successful `void` result represents an operation that completed without producing a payload.

```cpp
std::expected<void, InitError> initialize();
std::expected<Config, ConfigError> load_configuration();
std::expected<void, CheckError> check_config(const Config& config);
std::expected<Socket, NetError> connect();

auto startup()
{
  return ryx::run<"InitFailed">(initialize)
      .next<"ConfigFailed">(load_configuration)
      .next<"CheckFailed">(check_config)
      .next<"ConnectFailed">(connect);
}
```

The calls are equivalent to:

```text
initialize()                 -> expected<void, InitError>
load_configuration()         -> expected<Config, ConfigError>
check_config(config)         -> expected<void, CheckError>
connect()                    -> expected<Socket, NetError>
```

Neither `load_configuration` nor `connect` takes a dummy argument. If `check_config` needs the configuration to survive as the next operation's input, it should return that configuration, or an object containing it, on success.

A terminal over a chain ending in void uses a nullary success handler:

```cpp
auto status = ryx::run<"FlushFailed">(flush)
    .match(
        [] { return 0; },
        ryx::on<"FlushFailed">([](const auto&) { return 1; }));
```

### The meaning of success

The executor asks the returned result whether it holds a value. It doesn't use the payload itself as a condition.

```cpp
auto plan = ryx::run<"ReadFailed">([] {
      return std::expected<bool, std::errc>{false};
    })
    .next<"CheckFailed">([](bool value) {
      return std::expected<int, std::errc>{value ? 1 : 0};
    });
```

The second operation runs and the chain succeeds with zero. A successful false, zero, null pointer, empty string, empty optional or NaN is still a successful payload.

If a null pointer is an error in my application's domain, I must express that at the stage boundary:

```cpp
std::expected<Session*, SessionError> find_session(int id)
{
  auto* session = lookup(id);

  if (session == nullptr) {
    return std::unexpected(SessionError::not_found);
  }

  return session;
}
```

This keeps the error semantics in the function that understands the domain.

### Laziness and evaluation order

```cpp
auto plan = ryx::run<"ReadFailed">([&] {
      return read_file(path);
    })
    .next<"ParseFailed">(parse_port);

// callbacks are still pending
ryx::Result outcome = std::move(plan);
```

The distinction between evaluating a C++ argument and executing the stage is important. In the example above, reading happens inside the lambda, when the chain executes.

If I write `make_reader(path)` as the argument to `ryx::run`, that factory is evaluated when constructing the chain. Likewise, capture initialization and `.ctx()` string copying happen while building the plan.

Here is an example that demonstrates the difference:

```cpp
int calls = 0;

auto plan = ryx::run<"FirstFailed">([&] {
      ++calls;
      return std::expected<int, bool>{42};
    })
    .next<"SecondFailed">([&](int x) {
      ++calls;
      return std::expected<int, bool>{x + 1};
    });

assert(calls == 0);

ryx::Result result = std::move(plan);

assert(result && *result == 43);
assert(calls == 2);
```

Discarding a chain whose callbacks haven't been invoked simply destroys the stored callables and context.

### Branching inside a workflow

A chain prescribes a static sequence of stages. I can still take decisions inside an ordinary function:

```cpp
std::expected<Price, PricingError> price(const Order& order)
{
  if (order.quantity >= 100) {
    return bulk_price(order);
  }

  return regular_price(order);
}
```

```cpp
auto flow = ryx::run<"OrderFailed">(parse_order)
    .next<"PricingFailed">(price)
    .next<"AuthorizationFailed">(authorize);
```

That operation has one tag and the error type declared by `price`. If bulk pricing and regular pricing need independently identifiable failure causes, I can model those causes in the error type itself or define separate workflows.

ryx does not have a runtime graph builder or conditional stage registry. The stage sequence and declared failure set are known to the compiler.


## Working with std::expected

### Native expected

Your existing functions work directly in a chain. All of the standard expected operations remain available inside those functions and inside stage callbacks.

For instance, I can try a backup configuration before treating the read as a failure:

```cpp
auto config_port(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] {
        return read_file(path).or_else([](IoError) {
          return read_backup();
        });
      })
      .msg<"Unable to read configuration">()
      .next<"ParseFailed">(parse_port)
      .ctx("loading configuration");
}
```

If the backup succeeds, parsing runs normally. If it fails, `ReadFailed` carries the error returned by the backup. The same applies to `.transform_error()`: ryx preserves whatever typed error the stage ultimately returns.

This lets me recover locally when I have enough information to do so, and propagate failures to a higher layer when I don't.

### ryx::Result

I also provide an expected-backed result wrapper for code that prefers explicit success and failure markers:

```cpp
ryx::Result<int, std::errc> check_port(int port)
{
  if (port < 1 || port > 65535) {
    return ryx::err(std::errc::result_out_of_range);
  }

  return ryx::ok(port);
}
```

| Native expected | ryx |
|---|---|
| `std::expected<T, E>` | `ryx::Result<T, E>` |
| `return value;` | `return ryx::ok(value);` |
| `return {};` for successful void | `return ryx::ok();` |
| `return std::unexpected(error);` | `return ryx::err(error);` |

`ryx::err(error)` itself returns a standard `std::unexpected`, so it works with either result type. `ryx::ok()` and `ryx::ok(value)` are success markers for the ryx wrapper.

The wrapper also provides:

| Operation | Purpose |
|---|---|
| `has_value()`, `operator bool()` | Check the result. |
| `value()`, `*`, `->` | Access the successful value. |
| `error()` | Access the typed error. |
| `value_or(fallback)` | Return the value or a fallback. |
| `error_or(fallback)` | Return the error or a fallback. |
| `transform(fn)` | Transform the value. |
| `transform_error(fn)` | Transform the error. |
| `and_then(fn)` | Compose another result with the same error type. |
| `or_else(fn)` | Recover from or translate a failure, preserving the value type. |

`.and_then()` and `.or_else()` accept both standard expected and ryx results as callback return types, and return the type produced by the callback. `.transform()` and `.transform_error()` return ryx results. The accessors preserve reference categories and support moving payloads and errors.

For example, a materialized workflow can be transformed into a native expected:

```cpp
ryx::Result result = config_port("client.conf");

auto native = std::move(result).and_then(
    [](int port) -> std::expected<std::string, decltype(result)::error_type> {
      return std::to_string(port);
    });
```

The result's monadic operations follow expected semantics. The chain's `.next<"Tag">()` permits different error types at different stages.


### Access and fallback semantics

The result's success/error state is separate from the payload's value.

```cpp
ryx::Result<bool, bool> yes = ryx::ok(false);
ryx::Result<bool, bool> no = ryx::err(false);

assert(yes.has_value());
assert(!*yes);

assert(!no.has_value());
assert(!no.error());
```

Even when `T` and `E` are identical, the two branches remain distinct.

Use `value()` when you explicitly want checked value access. Like `std::expected::value()`, it throws a `std::bad_expected_access<E>` when invoked on a failed result in an exception-enabled build. The `bad_expected_access` owns the error it received, subject to the error type's construction requirements.

For explicit propagation or a build with exceptions disabled, check the result first:

```cpp
auto port = check_port(input);

if (!port) {
  return ryx::err(port.error());
}

return ryx::ok(*port);
```

`operator*`, `operator->` and `error()` require that the corresponding branch is active. They do not perform recovery or turn incorrect access into a new tagged error.

```cpp
ryx::Result<std::string, IoError> result = ryx::ok(std::string("client.conf"));

assert(result->size() == 11);

ryx::Result<int, IoError> missing = ryx::err(IoError::permission_denied);

auto port = missing.value_or(8080);
auto error = missing.error_or(IoError::not_found);
```

Here `port` is 8080 and `error` is `IoError::permission_denied`. Both fallback functions return by value. `value_or()` is unavailable for void. If evaluating the fallback is expensive or itself fallible, use `.or_else()`; its callback runs only on failure.

### transform

Use `.transform()` to map the successful value of a result without changing its error type.

```cpp
ryx::Result<int, IoError> port = ryx::ok(8080);

auto text = port.transform([](int value) {
  return std::to_string(value);
});

static_assert(std::same_as<
    decltype(text),
    ryx::Result<std::string, IoError>>);
```

If `port` had been a failure, the callback would have been skipped and the same error forwarded.

A transform can return void:

```cpp
auto done = port.transform([](int value) {
  publish_port(value);
});

static_assert(std::same_as<decltype(done), ryx::Result<void, IoError>>);
```

A successful void result can be transformed into a value by a nullary callback:

```cpp
ryx::Result<void, IoError> initialized = ryx::ok();

auto ready = initialized.transform([] {
  return 42;
});
```

The transformed value must be an object or void. Reference-returning transformations are rejected. For an intentional borrowed value, use a suitable view, pointer or reference wrapper and manage its lifetime.

### transform_error

Use `.transform_error()` to map an error without changing the success type.

```cpp
auto result = read_config_result(path);

auto public_result = std::move(result).transform_error(
    [](IoError error) {
      return ConfigurationError{.cause = error, .path = "client.conf"};
    });
```

If the read succeeded, its configuration is forwarded. If it failed, the error mapper executes once.

I can use the same operation on a native expected inside a tagged stage. The tag's failure type is inferred from the mapped result, so a transformed error can become the stage's cause without erasing its type.

This also means translating an error to a plain status code discards any information not carried in the new error type. If I need the underlying cause later, I include it in the new error object.

### and_then

Use `.and_then()` when a successful value feeds another fallible operation sharing the same error type.

```cpp
ryx::Result<int, IoError> port = ryx::ok(8080);

auto name = port.and_then(
    [](int number) -> ryx::Result<std::string, IoError> {
      return lookup_service_name(number);
    });
```

The failure branch forwards the existing `IoError`. The callback is skipped.

The callback can instead return `std::expected<std::string, IoError>`, in which case the expression's type is that native expected.

Changing the error type in an `.and_then()` callback fails compilation. That's the same error-type constraint that motivated chains in the first place. For heterogeneous operations, use tagged stages instead.

### or_else

Use `.or_else()` when an error can be handled locally.

```cpp
auto result = read_config_result(path).or_else(
    [](IoError error) -> ryx::Result<Config, IoError> {
      if (error == IoError::not_found) {
        return ryx::ok(default_configuration());
      }

      return ryx::err(error);
    });
```

If the configuration already exists, the recovery callback doesn't run. If the callback returns a successful default, subsequent operations see an ordinary success.

The callback can change the error type:

```cpp
auto result = read_config_result(path).or_else(
    [](IoError error) -> std::expected<Config, StartupError> {
      return std::unexpected(StartupError{.cause = error});
    });
```

The success type must remain `Config`, including when the callback returns a native expected. Recovery can't invent a different successful type for only one branch.

### Reference categories and move-only values

Result operations use explicit object parameters to retain the qualification of their receiver.

A mutable lvalue passes a mutable lvalue reference to the active payload or cause. A const lvalue passes a const lvalue reference. An rvalue permits moving the active object into the callback or returned result.

```cpp
using Owner = std::unique_ptr<Config>;

ryx::Result<Owner, IoError> owned = ryx::ok(std::make_unique<Config>());

auto socket = std::move(owned).and_then(
    [](Owner&& config) -> std::expected<Socket, IoError> {
      return connect_with_config(std::move(config));
    });
```

The callback consumes the configuration owner. If a result contains a move-only error, moving the result also lets a bypassed callback forward that error without copying it.

The same rule applies to `.transform_error()`:

```cpp
auto error = std::move(result).transform_error(
    [](std::unique_ptr<BackendError> cause) {
      return RequestError{.cause = std::move(cause)};
    });
```

If an operation needs to copy the inactive branch from an lvalue, the corresponding type must support that construction. Move the result when appropriate.

### Interoperating at application boundaries

The return type of an application function need not be ryx-specific.

```cpp
std::expected<Config, IoError> read_config(std::string_view path)
{
  auto input = read_file(path);

  if (!input) {
    return ryx::err(input.error());
  }

  return decode_config(*input);
}
```

Here the error return helper is accepted by native expected. On success, the function returns the domain value or another native expected.

A chain can consume that function next to one using `ryx::Result`. I don't need to make a library dependency aware of ryx just to use it in my workflow.

One distinction matters: native expected's own monadic constraints remain the standard library's constraints. A native `.and_then()` expects another native expected. ryx's result wrapper explicitly supports either result type in its `.and_then()` and `.or_else()`.


## Tags, messages and context

Each failure is an ordinary C++ object with a precisely defined type.

```cpp
ryx::Failure<"ReadFailed", IoError, "Unable to read configuration">
```

| Member | Contents |
|---|---|
| `failure.tag()` | The identity of the failed operation. |
| `failure.msg()` | The optional compile-time message. |
| `failure.cause` | The original typed cause returned by the stage. |
| `failure.ctx` | Owned context breadcrumbs as `std::vector<std::string>`. |

### Tags

```cpp
ryx::run<"ReadFailed">(read_settings)
    .next<"WriteFailed">(write_settings);
```

Both functions can return `std::errc::permission_denied`. They still produce two distinct failure types:

```cpp
ryx::Failure<"ReadFailed", std::errc>
ryx::Failure<"WriteFailed", std::errc>
```

The string is a non-type template parameter. The compiler knows which failure handler belongs to which operation, even when the underlying error types are identical. There is no runtime tag registry or string-based dispatch.

### Messages

```cpp
ryx::run<"ReadFailed">(read_settings)
    .msg<"Unable to read configuration">()
    .next<"ParseFailed">(parse)
    .msg<"Invalid configuration format">();
```

A message belongs to the latest tagged operation, takes no per-instance storage and is available as a static string view.

Each operation accepts one non-empty message. A child chain already has its own tags and messages, so attaching a message directly to an untagged child is rejected.

### Context

Context belongs to the entire chain. The position of `.ctx()` between stages doesn't limit it to the preceding stage.

```cpp
auto config(std::string_view path)
{
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .msg<"Unable to read configuration">()
      .ctx("loading configuration")
      .next<"ParseFailed">(parse_port)
      .ctx(path);
}
```

If either operation fails, both context entries are available in the failure.

`.ctx()` accepts a `std::string_view` and copies its text into owned storage. Runtime values such as request IDs, filenames or order IDs can be formatted into text before passing them in.

> [!NOTE]
> Owning runtime context can allocate during chain construction, even on success. The executor only collects the complete failure trace when an operation fails. A chain without context stores no context payload.

### Rendering a failure

I leave diagnostics to the application. With `std::errc` as the cause:

```cpp
auto report = [](const auto& failure) {
  std::println("{} [{}]", failure.msg(), failure.tag());

  for (const auto& context : failure.ctx) {
    std::println("  context: {}", context);
  }

  std::println("  cause: {}",
      std::make_error_code(failure.cause).message());

  return 1;
};
```

The same information can be returned to an HTTP client or sent as structured telemetry. A handler can inspect the typed cause to determine whether a failure should be retried, reported, or translated into an application response.


### Typed causes and causal chains

The cause is exactly the error object returned by the stage. It can be a small enum, an error code, a structure, a variant, a move-only owner or another application-defined type.

For example, an error can carry a host, a port and the reason a connection failed:

```cpp
struct NetworkError
{
  std::errc code;
  std::string host;
  int port;
};

std::expected<Socket, NetworkError> connect_with_details();
```

```cpp
auto status = ryx::run<"ConnectFailed">(connect_with_details)
    .msg<"Unable to connect to the database">()
    .ctx("opening database")
    .match(
        [](Socket&) { return 0; },
        ryx::on<"ConnectFailed">([](const auto& failure) {
          const NetworkError& cause = failure.cause;

          std::println("host: {}", cause.host);
          std::println("port: {}", cause.port);
          std::println("cause: {}",
              std::make_error_code(cause.code).message());

          return 1;
        }));
```

I can inspect any field, compare the exact error code or move an owned cause into another object. No conversion to a generic string is required.

A stage can also return its own causal hierarchy:

```cpp
template <class E>
struct CausedBy
{
  std::string message;
  E cause;
};

using QueryError = CausedBy<std::unique_ptr<NetworkError>>;
using DatabaseError = CausedBy<QueryError>;
using ServiceError = CausedBy<DatabaseError>;
```

If the connection stage returns a `ServiceError`, its handler receives a `ryx::Failure<"ConnectFailed", ServiceError>`. The original hierarchy remains intact:

```cpp
const auto& service = failure.cause;
const auto& database = service.cause;
const auto& query = database.cause;
const auto& network = *query.cause;
```

The storage and meaning of these domain-specific cause fields belong to the application. ryx preserves them by moving the returned error into the tagged failure.

A failure passing through five nested chains doesn't become five wrapper errors. The origin tag and its entire cause object remain available, accompanied by the context of the active scopes. The test for typed causes verifies that even the identity of a move-only, heap-owned underlying error is retained.

### Context and cause describe different things

Suppose an invoice request fails because a database query's connection was reset.

The application owns a cause hierarchy such as:

```text
QueryError
  message: could not read invoices
  cause:
    NetworkError
      code: connection_reset
      host: db.example.com
      port: 5432
```

The workflow adds its own diagnostic information:

```text
QueryFailed
  message: Could not load invoices
  context:
    - serving invoice request
    - reading invoice rows
```

The cause records the condition that made the operation fail. Context records what the application was trying to accomplish.

I can render both at the boundary without logging the same failure once per layer.

### Choosing what to report

The optional message is defined per operation and can be used for user-facing display when appropriate. Context is diagnostic text and may contain sensitive information.

For an HTTP service, I would normally return a stable application error code and a safe message, while recording the typed cause and relevant context in internal telemetry.

```cpp
ryx::on<"UserLoadFailed">([](const auto& failure) {
  log_internal_failure(failure);

  return Response{
      .status = 503,
      .body = "Unable to load your account"
  };
})
```

The library doesn't assign severity, redact secrets or automatically emit logs. Keep credentials, raw authorization headers and other sensitive input out of context strings.

### Explicit recovery at the boundary

A match can recover by producing a normal value:

```cpp
auto port = config_port(path).match(
    [](int value) { return value; },
    ryx::on<"ReadFailed">([](const auto& failure) {
      if (failure.cause == IoError::not_found) {
        return 8080;
      }

      return -1;
    }),
    ryx::on<"ParseFailed">([](const auto&) { return -1; }));
```

Returning a successful fallback from a match finishes that workflow; it doesn't resume its skipped stages. To recover and continue execution, use a recovery operation inside a stage, such as the earlier `.or_else()` example, or start another workflow explicitly.

A match can also return an expected with an application-defined error when its caller must decide what to do. All arms must return the same result type.

### Exhaustive handler design

The handler for a tag receives the precise `Failure<Tag, E, Message>` type. It can be declared explicitly:

```cpp
using ReadFault =
    ryx::Failure<"ReadFailed", IoError, "Unable to read configuration">;

auto on_read = [](const ReadFault& failure) {
  return failure.cause == IoError::permission_denied ? 403 : 404;
};
```

I can also use `const auto&` when I don't need to name the whole template type.

The following is valid when both tags belong to the workflow:

```cpp
auto status = config_port(path).match(
    [](int) { return 0; },
    ryx::on<"ParseFailed">(report),
    ryx::on<"ReadFailed">(report));
```

This example assumes `report` accepts both failure types and returns int. Handler order has no effect on dispatch.

There is no wildcard arm that silently absorbs every new tag. A shared generic callback can handle multiple tags, but I must explicitly list each tag using `ryx::on<"Tag">`. If I add a fallible stage later, I have to decide whether its error belongs in the shared handler or needs a new response.


## Composition and propagation

A child chain remains a typed workflow. I can return it from a function and compose it as a single operation in another chain.

```cpp
auto load_config()
{
  return ryx::run<"ReadFailed">(read_settings)
      .msg<"Unable to read configuration">()
      .next<"ParseFailed">(parse_port)
      .ctx("loading configuration");
}

auto setup()
{
  return ryx::run<"InitFailed">(initialize)
      .next(load_config)
      .next<"ConnectFailed">(connect_port)
      .ctx("initializing client");
}

auto startup()
{
  return ryx::run<"BootFailed">(boot)
      .next(setup)
      .next<"ServeFailed">(serve)
      .ctx("starting application");
}
```

Here `boot` and `initialize` return successful void when their jobs succeed. `read_settings` takes no arguments.

If reading fails, the original error propagates through both parent chains. Parsing, connecting and serving are skipped.

```text
Unable to read configuration [ReadFailed]
  context: starting application
  context: initializing client
  context: loading configuration
  cause: Permission denied
```

The outer match sees all six possible failure tags:

```cpp
auto status = startup().match(
    [] { return 0; },
    ryx::on<"BootFailed">([](const auto&) { return 1; }),
    ryx::on<"InitFailed">([](const auto&) { return 2; }),
    ryx::on<"ReadFailed">([](const auto&) { return 3; }),
    ryx::on<"ParseFailed">([](const auto&) { return 4; }),
    ryx::on<"ConnectFailed">([](const auto&) { return 5; }),
    ryx::on<"ServeFailed">([](const auto&) { return 6; }));
```

This assumes `serve` succeeds with void. The intermediate layers have no handlers or generated result objects of their own. Context follows the active chain scopes from outermost to innermost; a successful child's context isn't included in a later unrelated failure.

## Sync and async

A tagged coroutine stage returns a task wrapping a result. In the opening example, `load_user` returns `ryx::task<std::expected<User, DbError>>`, so the entire authentication chain becomes asynchronous.

```cpp
auto outcome = co_await authenticate(header);
```

The synchronous token verification runs when the chain is awaited. If it fails, the user-loading coroutine is never started.

Match handlers can also be coroutines:

```cpp
auto status = co_await config_port(path).match(
    [](int) { return 200; },
    ryx::on<"ReadFailed">([](const auto& failure) -> ryx::task<int> {
      co_await report_error(failure);
      co_return 503;
    }),
    ryx::on<"ParseFailed">([](const auto&) { return 400; }));
```

Even though `config_port` is synchronous, the async error handler makes the match a lazy `ryx::task<int>`. Every handler returns the same underlying type, either directly or through a task.

The composed pipeline runs in a single executor coroutine, including nested chains. Individual operation coroutines and async handlers retain their own frames. There is no scheduler, thread pool or automatic parallelism. Stages execute sequentially, and blocking code still blocks its calling thread.

## Consuming a chain

### Direct matching

```cpp
auto code = config_port(path).match(
    [](int port) { return port == 443 ? 0 : 1; },
    ryx::on<"ReadFailed">([](const auto&) { return 2; }),
    ryx::on<"ParseFailed">([](const auto&) { return 3; }));
```

Exactly one handler executes. All handlers must agree on the return type. They can return a primitive, a custom object, void, an expected/result or a task.

The success payload and the failure object are passed by lvalue. A successful void operation invokes the success handler with no arguments. Move a payload explicitly if the handler needs to take ownership of it.

### Retaining the outcome

Matching is optional. If I need to store an outcome or pass it to another API, I materialize it as a result:

```cpp
ryx::Result outcome = config_port(path);

if (outcome) {
  use(*outcome);
}
else {
  std::visit([](const auto& failure) {
    report_failure(failure);
  }, outcome.error());
}
```

Class template argument deduction produces the combined error type:

```cpp
using ConfigOutcome = ryx::Result<
    int,
    std::variant<
        ryx::Failure<"ReadFailed", IoError, "Unable to read configuration">,
        ryx::Failure<"ParseFailed", JsonError>>>;
```

I can return the chain from a function declaring that outcome:

```cpp
ConfigOutcome load_port(std::string_view path)
{
  return config_port(path);
}
```

Direct `.match()` dispatches the outcome without materializing the variant. This is useful when the workflow already knows what to do with each failure.

| Chain consumption | Return |
|---|---|
| Synchronous chain converted to `ryx::Result` | Materialized outcome |
| Synchronous `.match()` | Handler's return value |
| `co_await async_chain` | Materialized outcome |
| Async chain converted to `ryx::task<Outcome>` | Lazy task |
| Async `.match()` | Lazy task returning the handler's output |

A named chain is extended or consumed with `std::move(chain)`.

## Wrapping throwing code

If I call a throwing library, I can explicitly make the exception part of a stage's failure contract:

```cpp
auto config_size(std::filesystem::path path)
{
  return ryx::run<"ConfigSizeFailed">(
      [path = std::move(path)]() -> std::expected<std::uintmax_t, std::exception_ptr> {
        try {
          return std::filesystem::file_size(path);
        }
        catch (const std::filesystem::filesystem_error&) {
          return std::unexpected(std::current_exception());
        }
      })
      .ctx("reading configuration");
}
```

The failure cause is the original exception pointer, including nested exceptions attached to it. For an asynchronous operation, place the `co_await` inside the try block.

If an exception escapes a callback, it propagates normally. A synchronous terminal call throws to its caller; an exception-enabled task stores the exception and rethrows it when awaited. Explicitly returned failures participate in the tagged match contract.

## Ownership and lifetimes

- Chains own their callables by value. Anything captured by reference or through a view must remain alive until the chain finishes.
- Intermediate values and failure objects stay alive through their consumers, including asynchronous handlers across suspension.
- If a handler returns something borrowing from an intermediate value, give that output independent ownership before using it outside the chain.
- Context owns its copied strings.
- Tasks are move-only and consumed once. Await a named task with `co_await std::move(task)`.
- Operations completed before a failure are not rolled back. Use RAII or explicit compensation where required.


### Borrowing from an earlier result

Returning a view into an earlier payload is valid as long as it is consumed before the chain releases the owning object.

```cpp
auto plan = ryx::run<"ReadFailed">([] {
      return std::expected<std::string, bool>{"hello world"};
    })
    .next<"SliceFailed">([](std::string& text) {
      return std::expected<std::string_view, bool>{
          std::string_view(text).substr(0, 5)};
    });

auto length = std::move(plan).match(
    [](std::string_view word) { return word.size(); },
    ryx::on<"ReadFailed">([](const auto&) { return std::size_t{0}; }),
    ryx::on<"SliceFailed">([](const auto&) { return std::size_t{0}; }));
```

The handler sees the text while the original string is alive. The length is an independent value.

If I need the text itself after execution, I return an owned string:

```cpp
[](std::string_view text) {
  return std::string(text);
}
```

A materialized result containing `std::string_view` owns the view, not its backing string. The same distinction applies to spans, pointers and reference wrappers.

### Moving values through stages

The stage receives a reference to the previous success payload. This allows me to decide whether to borrow, mutate or move it.

```cpp
auto plan = ryx::run<"OpenFailed">(open_resource)
    .next<"ConsumeFailed">([](std::unique_ptr<Resource>& resource) {
      return consume(std::move(resource));
    });
```

After moving the pointer, the earlier expected remains alive but holds its moved-from payload. A different callback that needs that object must receive an independently preserved owner.

For non-movable payloads, retain them in place and consume them by reference. Direct matching is particularly useful if ownership cannot be transferred into a terminal result.

### Cancellation and destruction

A pending task owns its coroutine frame. Destroying it before starting releases the stored arguments without running the body.

Once a parent coroutine awaits the task, its awaiter takes ownership of the frame. Destroying the owning suspended execution destroys its active awaiters and retained stage objects. Ordinary RAII cleanup still runs.

This is different from requesting cooperative cancellation of an operation running in another thread or an external event loop.

The library doesn't provide a cancellation token, interrupt a blocking operation or make arbitrary I/O callbacks safe after their coroutine has been destroyed. Awaitables that register a coroutine handle must ensure their own deregistration and synchronization on destruction.

The test harness uses a manual event whose awaiter unregisters itself when destroyed. That lets the cancellation tests verify that no waiter still points at a destroyed coroutine.

### Captures and asynchronous creation

A named task is lazy, even when creating it allocates a frame. Be careful with temporary coroutine lambda objects whose captures may be accessed after the lambda object has been destroyed.

ryx retains the callables it owns for the lifetime of its execution. This is one reason an asynchronous child frame retains its child chain object, rather than keeping only the child's success payload.

For a workflow returned to another scope, use owning captures for data that may otherwise disappear:

```cpp
auto config_for(std::string path)
{
  return ryx::run<"ReadFailed">([path = std::move(path)] {
        return read_file(path);
      })
      .next<"ParseFailed">(parse_port);
}
```

The callable owns the path. If the callback instead captured a reference to the function's local parameter, returning the lazy chain would leave a dangling reference.

## Design boundaries

ryx deliberately has a narrow job: compose typed fallible operations into workflows that stop at the first failure.

- Stages are statically composed; the library does not construct arbitrary dynamic execution graphs.
- A single run processes one workflow sequentially. Race, join and fan-out behavior belong to the application's operations or async infrastructure.
- A result may hold one failure. Failures are not accumulated across later operations after a stage stops the chain.
- A chain is consumed through implicit result/task conversion, matching or awaiting. There is no separate `.resolve()`, `.result()`, `.done()`, `.unwrap()` or `.expect()` terminal.
- The result wrapper has its own expected-style monadic operations; these are distinct from the chain builder.
- Operations that need error recovery before the pipeline continues must implement that recovery within the stage or return another successful result.
- A stage's causal hierarchy is its own error object. The library preserves it rather than reconstructing a stack trace from arbitrary application code.
- Tags are checked by the compiler; arbitrary string-literal editor completion is not part of the library.
- Nesting depth and context count have no library-imposed numerical cap. Compiler template limits, memory and practical compile times still matter.
- The no-context case is designed to eliminate executor-side diagnostic allocations on synchronous paths. Application payloads, callables and context can allocate.
- Allocation elision and machine-code optimization depend on the compiler. The library does not guarantee that a coroutine frame is dynamically allocated or elided on every build.


## Compile-time guarantees

| Invalid operation | Result |
|---|---|
| Missing or unknown match tag | Compile error |
| Duplicate match arm | Compile error |
| Duplicate stage tag, including nested children | Compile error |
| Match handlers with incompatible return types | Compile error |
| Tagged operation returning a plain value or plain void | Compile error |
| Empty or repeated message on a stage | Compile error |
| Message attached to an untagged child chain | Compile error |

The [tests](tests/) include dedicated coverage for native expected, result observers and monadic operations, recovery, nested composition, async segments, context, move-only payloads, lifetime handling and compile-time rejection.

## How it works


### Source layout

The public API is small. Most of the implementation is concerned with proving the structure of the chain at compile time and keeping values alive for as long as they are needed.

```text
include/ryx/
├── ryx.hpp
├── result.hpp
├── failure.hpp
├── task.hpp
├── task_output.hpp
├── held.hpp
└── chain/
    ├── callback.hpp
    ├── chain.hpp
    ├── context.hpp
    ├── stage.hpp
    ├── tags.hpp
    ├── match.hpp
    └── execute/
        ├── sync.hpp
        ├── async.hpp
        └── frames.hpp
```

| File | Responsibility |
|---|---|
| `ryx.hpp` | Public entry points and result deduction. |
| `result.hpp` | Expected-backed result, observers and monadic operations. |
| `failure.hpp` | Structural string template parameters and typed failures. |
| `stage.hpp` | Stage and child-chain types, payload and failure inference. |
| `chain.hpp` | Construction, immutable type extension, context and terminal selection. |
| `callback.hpp` | Invocation rules for values, void and coroutine completions. |
| `tags.hpp` | Compile-time uniqueness, composition and match coverage. |
| `match.hpp` | Typed handler overloads and terminal return-type validation. |
| `context.hpp` | Breadcrumb ownership and collection. |
| `execute/sync.hpp` | Compile-time recursive synchronous execution. |
| `execute/async.hpp` | Fused synchronous segments and asynchronous boundaries. |
| `execute/frames.hpp` | Storage of stage outcomes, child chains and pending failure arguments. |
| `held.hpp` | Aligned in-place storage with conditional lifetime tracking. |
| `task.hpp` | Coroutine ownership, suspension and continuation transfer. |
| `task_output.hpp` | Storage of completed task outputs and escaped exceptions. |

The names in the following subsections refer to the implementation. They are not additional public API.

### What exactly happens when I call run and next?

Consider three ordinary functions:

```cpp
std::expected<int, ReadError> first();
std::expected<double, ParseError> second(int value);
std::expected<void, WriteError> third(double value);
```

```cpp
auto plan = ryx::run<"ReadFailed">(first)
    .next<"ParseFailed">(second)
    .next<"WriteFailed">(third);
```

At the first call, `run` creates a `Tagged<"ReadFailed", Fn, ValueSlot<void>>` operation and a `Stage<Start, Operation>`. At each subsequent call, `next` wraps the existing tail in a new stage.

The structures are roughly:

```text
Chain
  tail: Stage
    previous: Stage
      previous: Stage
        previous: Start
        operation: Tagged<"ReadFailed", First>
      operation: Tagged<"ParseFailed", Second>
    operation: Tagged<"WriteFailed", Third>
```

The physical object contains the three callables and any capture state. There is no linked list of separately allocated nodes; the previous stage is embedded as a member of the next stage.

This is why I can use a lambda without converting it into a type-erased callable.

The compiler derives, for each stage:

- Its callable return type.
- The type of its success payload.
- Its typed error and corresponding `Failure` specialization.
- Whether that return type is wrapped in a task.
- The set of possible failures up to this point.
- The total stage count.

For example:

```cpp
using Plan = decltype(plan);
using Outcome = Plan::Outcome;

static_assert(std::same_as<Plan::Payload, void>);
static_assert(!Plan::ASYNC);
static_assert(std::same_as<
    Outcome,
    ryx::Result<void, std::variant<
        ryx::Failure<"ReadFailed", ReadError>,
        ryx::Failure<"ParseFailed", ParseError>,
        ryx::Failure<"WriteFailed", WriteError>>>>);
```

These are properties of the type. There is no runtime pass to discover which stages exist.

Changing `.msg()` on the latest stage constructs a new stage type whose failure has the additional message template parameter. The callable remains the same.

Adding the first `.ctx()` changes the chain from `Chain<Tail, false>` to `Chain<Tail, true>`. Adding additional breadcrumbs updates that contextual chain's owned storage.

### Empty objects and object layout

Each `Stage` contains members equivalent to:

```cpp
[[no_unique_address]] Previous previous;
[[no_unique_address]] Operation operation;
```

The tagged operation contains its callable in another `[[no_unique_address]]` member. The chain tail, empty no-context marker and match-arm callables follow the same idea.

When the callables are distinct stateless lambdas, the compiler can overlap empty subobjects:

```cpp
auto plan = ryx::run<"A">([] {
      return std::expected<int, bool>{1};
    })
    .next<"B">([](int x) { return std::expected<int, bool>{x + 1}; })
    .next<"C">([](int x) { return std::expected<int, bool>{x + 1}; })
    .next<"D">([](int x) { return std::expected<int, bool>{x + 1}; })
    .next<"E">([](int x) { return std::expected<int, bool>{x + 1}; });

std::println("{}", sizeof(plan));
```

On a compiler and ABI that overlap those empty members, the object can be one byte, the minimum size of a complete C++ object. That property isn't a promise that every chain is one byte.

```cpp
int value = 42;

auto captures = ryx::run<"A">([value] {
  return std::expected<int, bool>{value};
});
```

Here the lambda owns the captured integer. The closure needs storage, and so does the enclosing chain. A function pointer also requires storage. The optimizer can sometimes eliminate the complete chain object when it sees all operations and their lifetimes.

The size of the plan and the size of its execution are separate concepts. A one-byte plan can execute operations that hold substantial objects, allocate memory or open resources. The chain object describes that work; it doesn't contain the returned results until the work runs.

### FixedString and failure layout

The tag is a structural non-type template parameter:

```cpp
template <std::size_t N>
struct FixedString
{
  char text[N]{};

  consteval FixedString(const char (&literal)[N])
  {
    for (std::size_t i = 0; i < N; ++i) {
      text[i] = literal[i];
    }
  }

  constexpr std::string_view view() const noexcept
  {
    return {text, N - 1};
  }
};
```

C++ permits a structural type of this form to be supplied as a template argument. The bytes of the literal participate in the type's identity.

```cpp
using ReadFault = ryx::Failure<"ReadFailed", std::errc>;
using WriteFault = ryx::Failure<"WriteFailed", std::errc>;

static_assert(!std::same_as<ReadFault, WriteFault>);
```

The failure itself is effectively:

```cpp
template <FixedString Tag, class E, FixedString Message = "">
struct Failure
{
  static constexpr auto TAG = Tag;

  E cause;
  std::vector<std::string> ctx;

  static constexpr std::string_view tag() noexcept
  {
    return TAG.view();
  }

  static constexpr std::string_view msg() noexcept
  {
    return Message.view();
  }
};
```

There is no string member for the tag or message. Their character storage is static. Calling either accessor produces a view into those compile-time literals.

The vector member is part of the failure layout even when the originating chain has no context; it is then empty. Empty vectors don't request heap storage just to represent no breadcrumbs.

The no-context chain itself has no breadcrumb container.

```cpp
using Plain = ryx::Failure<"ReadFailed", std::errc>;
using Described =
    ryx::Failure<"ReadFailed", std::errc, "Unable to read">;

static_assert(sizeof(Plain) == sizeof(Described));
static_assert(alignof(Plain) == alignof(Described));
```

The metadata test verifies the same layout for a move-only cause. It also verifies that adding a compile-time message doesn't change the corresponding chain's size or alignment.

### How the compiler checks uniqueness

Each stage contributes a `Tags<Fault>` set. A child chain contributes its complete set.

A parent combines them through:

```cpp
using Failures = decltype(
    Previous::Failures::append(typename Operation::Failures{}));
```

The tag set uses indexed keys built from empty base types. The underlying idea is represented by:

```cpp
template <FixedString Tag>
struct TagKey {};

template <std::size_t I, class Entry>
struct IndexedKey : TagKey<Entry::TAG> {};
```

A complete tag set inherits an indexed base per entry:

```text
TagSet
  IndexedKey<0, ReadFailure>
    TagKey<"ReadFailed">
  IndexedKey<1, ParseFailure>
    TagKey<"ParseFailed">
  IndexedKey<2, ConnectFailure>
    TagKey<"ConnectFailed">
```

To append another set, ryx checks whether each incoming tag key is already a base of the previous set:

```cpp
static_assert((!std::is_base_of_v<TagKey<Incoming::TAG>, Keys> && ...),
              "ryx requires unique tags across the chain");
```

If a parent already contains `ReadFailed`, a child containing that tag cannot be added. The same applies to two sibling children with overlapping tags.

The check depends on the tag alone. Adding different messages or returning different causes doesn't make duplicate tags valid.

This uses native compiler type relationships instead of performing runtime string comparisons or maintaining a registry. The compile-time work still grows with the chain; I don't claim constant compilation time as the number of stages increases.

### Exact match coverage

The arm returned by `ryx::on<"ReadFailed">(fn)` has the tag in its type. The matcher checks that the number of arms equals the number of failures and tests a conversion to the corresponding tag base for every expected tag:

```cpp
sizeof...(Entries) == sizeof...(Arms) &&
(std::is_convertible_v<
    TagSet<std::index_sequence_for<Arms...>, Arms...>*,
    TagKey<Entries::TAG>*> && ...)
```

An absent base fails that conversion. Duplicate occurrences produce ambiguous conversions. An extra unknown tag cannot coexist with a complete set of known tags because the number of arms must match.

After the coverage check succeeds, the handler overload set inherits the arms and exposes their call operators.

```cpp
template <class... Arms>
struct MatchArms : Arms...
{
  using Arms::operator()...;
};
```

An arm's call operator accepts a `Failure` with that exact tag, along with its inferred cause and message. The ordinary overload resolver selects the right handler.

This explains why there is no linear runtime search through the arms and why rearranging their order has no semantic effect.

The matcher separately determines each callback's completion type. If any completion is a task, it unwraps the task's type for this comparison. The underlying types must match.

### Executing a synchronous chain

For a synchronous chain, `Chain::_finish` selects `SyncExecutor::run` at compile time.

The executor begins with a cursor containing a reference to the chain's tail and its routes for success and failure. The initial value is the internal unit marker.

The control flow is approximately:

```cpp
template <class R, std::size_t I, class Tail, class Route, class Input>
static R walk(Tail& tail, Route& route, Input& input)
{
  if constexpr (I == Tail::COUNT) {
    return route.on_value(input);
  }
  else {
    return step<R, I>(tail, route, input);
  }
}
```

`operation_at<I>()` locates the operation using compile-time indices.

Each ordinary stage invokes its callable once. The returned expected object remains alive while the executor examines its active branch.

If the call fails, the equivalent operation is:

```cpp
auto failure = Operation::failure(returned, context);
return route.on_failure(failure);
```

The rest of the chain is never invoked.

On success:

```cpp
return walk<R, I + 1>(tail, route, payload(returned));
```

The next stage borrows the current result's payload. The previous stage's result survives the recursive call, so there is no forced move or copy between each pair of stages.

The source contains recursion; it does not require dynamic runtime recursion. Each index is a different template instantiation. In an optimized build, the compiler has an opportunity to inline these calls, eliminate temporary aggregates and reduce the flow to branches over the returned result states.

Actual generated code depends on operation size, branching, captures, compiler choices and the surrounding application.

### Nested synchronous execution

For a child chain, the executor invokes the child-producing callable and executes the resulting chain using the same terminal error route. Its success route becomes a continuation for the parent's next stage.

```text
parent stage
    |
    v
construct child
    |
    v
child stage A
    |
    v
child stage B
    |
    v
resume parent suffix
```

If either child stage fails, it calls the original error route directly.

No intermediate variant is needed. No parent callback receives an error that it has to unwrap and re-tag. The continuation receives the child's success value by reference while its backing storage is still alive.

The parent continuation uses the parent's context scope. That is why a successful child's breadcrumbs aren't included when a later parent operation fails.

### Direct matching versus materializing

The chain computes a type called `Outcome` using the failure set's `Outcome<Payload>` alias:

```cpp
template <class T>
using Outcome = Result<T, std::variant<Entries...>>;
```

A result terminal constructs one of two branches:

```text
success: final payload
failure: variant containing the exact tagged failure
```

In the failure branch, only the active alternative is constructed. The variant's object size must accommodate its largest alternative and discriminator, subject to the standard library's layout.

The result is then available for later inspection, storage, returning from functions or further monadic operations.

A direct match terminal uses the same executor but installs the user-supplied success and error callbacks. The chosen error arm receives the concrete failure object and returns directly.

That path avoids constructing and later inspecting the combined error variant. It still constructs the individual tagged failure on a failure path, including its empty or populated context vector.

For synchronous chains with small payloads, the optimizer can frequently eliminate many temporary objects. On larger payloads, or when results must escape a function, those moves and lifetime boundaries can affect generated code.

### Why group synchronous operations in an async chain?

An async chain may look like this:

```text
parse
validate
await authorization
price
check limits
await reservation
publish
```

There are only two actual coroutine boundaries. Parsing, validation, pricing and limit checking are regular function calls.

Creating a coroutine wrapper for every operation would introduce additional coroutine state and potential allocation costs. The current executor instead identifies the asynchronous stage indices at compile time and drives contiguous synchronous ranges directly.

```text
segment 0: parse + validate
boundary 0: await authorization

segment 1: price + check limits
boundary 1: await reservation

suffix: publish
```

The executor's `_boundaries()` constructs a compile-time array of the flattened indices whose `StageFrame::ASYNC` flag is true.

Each `StageAwaiter<Run, Begin, End>` executes the preceding synchronous range in `await_ready()`. If any of those stages fails, the asynchronous operation at the end of that range isn't invoked.

If the range succeeds, the awaiter obtains the actual task for the asynchronous operation and transfers control to it via its awaiter.

In `await_resume()`, the executor retrieves the operation's result, destroys its completed task frame and checks the returned success/error state.

The outer coroutine combines those boundaries using a short-circuiting fold:

```cpp
const bool completed =
    (co_await StageAwaiter<Run, begin, boundary>{run} && ...);
```

The actual template arguments are indexed from the computed boundaries. The synchronous suffix executes only if the fold completed successfully.

The source deliberately finishes the fold before testing the suffix condition, because GCC 14 miscompiles the combined form. This is a compiler workaround in the current implementation.

### Flattening nested asynchronous chains

An untagged child does not contribute an extra executor coroutine. Its `StageFrame` contributes one entry for constructing the child object and all the entries from its own `ChainFrame`.

```text
parent
  Validate
  child factory
    ReadToken
    AwaitUser
    ParseUser
  ExecuteOrder
```

The flattened execution order contains:

```text
0 Validate
1 construct child
2 ReadToken
3 AwaitUser
4 ParseUser
5 ExecuteOrder
```

The child factory remains lazy because its callable might depend on an earlier payload. The frame's type knows how large the child will be, even before its value exists.

A `ChainFrame<Stage<Previous, Operation>, OnFailure>` owns the frame for the previous part and the current operation. `locate<I>()` resolves the flattened index to the correct stage and supplies references to its callable, input and active context.

The outer coroutine stores those frame structures as part of its execution state. Their memory does not require a separate heap allocation for each stage.

Your task-returning operations still have their own coroutine frames. The executor awaiting an operation is another coroutine; the performance win is avoiding additional executor frames solely because the workflow has nested children or many stages.

### Failure arguments and asynchronous terminals

A synchronous failure handler needs the tagged failure only for the duration of its invocation.

An asynchronous error handler might suspend and read its failure argument later. A local failure destroyed immediately after producing the handler's task would leave that task with a dangling reference.

`StageFrame` computes whether the selected error arm returns a task:

```cpp
static constexpr bool AWAITS_FAILURE =
    CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC;
```

When that flag is true, the tagged failure gets a retained storage slot. The executor constructs the failure there and captures the handler's task. That object remains alive while the handler is awaited.

For synchronous error arms, it can invoke the callback on a local failure instead.

The same lifetime rule applies to success arguments: the final payload stays alive through the async success handler's completion. These rules are particularly important for pointers, views and references into earlier stages.


### In-place storage and immovable intermediate values

`Held<T>` exists because the executor needs to reserve space for a typed object before it knows whether execution will reach that object.

For instance, an async suffix shouldn't construct its values if an earlier stage fails. An object in a later stage may require a constructor argument from an earlier result. It may also be non-copyable and non-movable.

The storage is an aligned byte array:

```cpp
alignas(T) std::byte _storage[sizeof(T)];
```

Construction uses direct initialization from a callable:

```cpp
::new (static_cast<void*>(_storage)) T(std::forward<Fn>(fn)());
```

Constructing the value directly from the returned prvalue allows an immovable object to be created in the slot without first constructing a temporary that must be moved into it.

For a non-trivially destructible type, the slot records whether construction succeeded. Its destructor checks that flag and destroys only a live object. For a trivially destructible type, the lifetime flag is replaced with an empty marker.

The default constructor is defined outside the class to avoid value-initialization clearing the entire raw storage before anything has been constructed in it.

Consider a synchronous stage returning an immovable mutex:

```cpp
auto plan = ryx::run<"CreateFailed">([] {
      return std::expected<std::mutex, bool>(std::in_place);
    })
    .next<"LockFailed">(
        [](std::mutex& mutex) -> ryx::task<std::expected<int, bool>> {
          const std::scoped_lock lock(mutex);
          co_return 42;
        });
```

The executor can keep the original `std::expected<std::mutex, bool>` in place and pass a reference to the mutex to the next callback. It doesn't need to move the mutex out of one result and into another.

This support applies to intermediate values whose consumers can borrow them. Returning an immovable final payload as a materialized result requires additional construction capabilities; the direct-match terminal is appropriate when the value can be consumed in place.

### Conditional frame retention

A tagged frame only reserves the storage required by its operation and terminal.

The current retention condition is:

```cpp
static constexpr bool RETAIN =
    !std::is_void_v<typename Operation::Payload> || AWAITS_FAILURE;
```

A successful non-void result may be borrowed by a later operation, so it is stored.

A void stage has no payload to keep for the next callback. If its error handler is synchronous, the result can remain local to the operation's execution. If its error handler is async, the frame retains the necessary outcome and tagged failure storage.

A child frame retains the child chain object itself. Later callbacks can borrow state from the child's callables and context, so destroying the child immediately after obtaining its final payload could invalidate those references.

Child scopes also retain their own linked context nodes when needed.

These are compile-time layout decisions. There is no dynamic list of live values maintained by a separate allocation manager.

### The task type

`ryx::task<T>` is an owning, lazy coroutine type. It is a move-only object holding a `std::coroutine_handle<promise_type>`.

The promise contains:

- Storage for the task's output or exception.
- A continuation to resume when the task completes.

The coroutine initially suspends:

```cpp
std::suspend_always initial_suspend() const noexcept
{
  return {};
}
```

The call that creates a task can allocate its coroutine frame, initialize its parameters and construct its promise. Its body doesn't execute until the task is awaited.

The awaiter takes ownership of the frame from the task:

```cpp
auto operator co_await() && noexcept
{
  if (!_frame) {
    std::terminate();
  }

  return Awaiter(std::exchange(_frame, {}));
}
```

When awaited, it puts the parent coroutine's handle in the child promise and returns the child handle from `await_suspend()`.

```cpp
Handle await_suspend(std::coroutine_handle<> parent) noexcept
{
  _frame.promise().continuation = parent;
  return _frame;
}
```

Returning a handle lets C++ transfer execution to the child coroutine. When the child reaches its final suspend, the final awaiter returns the saved continuation.

```text
parent awaits child
        |
        v
child executes or suspends on I/O
        |
        v
child reaches final suspend
        |
        v
resume parent
        |
        v
parent retrieves child's output
```

The awaiter retrieves the result through the promise. Its destructor destroys the owned coroutine frame. Moving tasks transfers ownership; destroying a task that was never awaited releases its frame and captures without executing its body.

The implementation has no task queue, thread pool or scheduling policy. An application or I/O awaitable is responsible for resuming a coroutine that suspends on an external event.

### Promise output storage

The task's promise inherits `TaskOutput<T>`, which chooses its own representation according to the output type.

For non-trivially destructible outputs, the current implementation reserves one aligned buffer sized to fit either the output or a `std::exception_ptr`. The two alternatives share that buffer because a completed task can return a value or expose an escaped exception.

```text
TaskOutput<T> (non-trivial T)

storage: max(sizeof(T), sizeof(std::exception_ptr))
state: empty | value | exception
```

The state selects the destructor and the result retrieval path.

For trivially destructible outputs, it uses a `Held<T>` value slot and an exception pointer. The value slot omits a destruction flag.

For `void`, there is no value storage; the promise only needs to record an escaped exception.

These specializations avoid paying for a generic output variant and lifetime machinery when the actual output type doesn't need them.

### Constructing a terminal result directly

The asynchronous executor can bind its terminal to the enclosing coroutine promise.

```cpp
template <class T>
struct OutputLink
{
  TaskOutput<T>* output = nullptr;
};
```

The specialized promise constructor connects that pointer to the promise itself.

When a synchronous terminal finishes inside an async chain, it can construct its output directly in the promise's storage through `.store(fn)`. A lightweight `Stored` marker tells `return_value()` that the result has already been constructed.

This avoids an unnecessary intermediate output object solely to move it into the coroutine promise.

Retrieving the completed value from the task still follows the task's normal value-return semantics. The point of this optimization is to avoid the extra terminal-to-promise move, not to claim every type can leave a coroutine without any move.

### Result wrapper layout

`ryx::Result<T, E>` uses a native expected internally. For a non-void payload, the success alternative is held in an internal `OkValue<T>` structure.

```cpp
using Stored =
    std::conditional_t<std::is_void_v<T>, void, detail::OkValue<T>>;

std::expected<Stored, E> _expected;
```

Wrapping the payload keeps permissive payload types such as `std::any` from participating unexpectedly in expected's conversion checks. A result must retain its distinct success and error branches even when the successful type accepts almost anything.

The public dereference and value accessors expose the actual payload, not the internal success marker.

For `.transform()`, the wrapper constructs the transformed payload directly through an invocation adapter. This matters for transformed outputs that cannot be copied or moved.

The wrapper delegates storage and branch handling to expected while providing native and ryx callback interoperability for `.and_then()` and `.or_else()`.

### Context collection algorithm

There are two distinct costs: owning context strings and assembling the eventual failure trace.

The contextual chain owns a `Breadcrumbs` object containing:

```cpp
std::variant<std::string, std::vector<std::string>> _frames;
```

The common single-breadcrumb case stores one string rather than allocating a vector for one entry. Whether the string itself allocates depends on its length and the standard library's string representation.

When a second breadcrumb is appended, the first string and new string are moved into vector storage. Further breadcrumbs append to the existing vector.

During execution, an active scope contains:

```cpp
struct Context
{
  Breadcrumbs& frames;
  const Context* parent;
};
```

Nested scopes point to their parents.

```text
root context:
  "starting application"

child context:
  "opening database" --> root

grandchild context:
  "querying invoices" --> child
```

On success, the executor doesn't merge those strings into another vector.

On failure, `_collect_context()` first traverses the active linked scopes to count their entries. If there is no context, it returns an empty vector.

If one scope accounts for every entry, it takes that scope's vector directly or creates a one-entry vector for its single-string representation.

For multiple scopes, it creates a correctly sized output vector once, then traverses the linked list again. Starting with the innermost scope, it moves each scope's strings into the appropriate suffix of the output.

```text
final vector:
  [root entries][child entries][grandchild entries]
```

The traversal starts from the failed operation's active scope and walks toward the root. The output order is the reverse of that traversal, preserving the original order within each scope.

This is linear in the active scope count and total number of breadcrumb entries. The context collector doesn't repeatedly concatenate vectors or copy every diagnostic string at each nesting boundary.

### Exception-enabled and exception-disabled builds

Most of the core implementation expresses failure through returned results. The core headers do not contain user-level throw or catch expressions, and tags and routing do not depend on RTTI.

Tasks still include exception output handling through `std::exception_ptr`, `std::current_exception()` and `std::rethrow_exception()`. The promise representation is not conditionally changed when a translation unit is compiled with exceptions disabled.

This is important when a task crosses a translation-unit boundary. The consumer and producer must agree on the promise's layout when accessing the coroutine frame.

The mixed-mode integration test compiles a task producer with `-fno-exceptions` and consumes its task in an exception-enabled translation unit. It checks the promise size and awaits the expected value.

This verifies that tested cross-mode case. It does not imply arbitrary ABI compatibility across different compilers, standard libraries or compiler versions.

The application's own diagnostic renderer may independently require RTTI, for example when inspecting polymorphic nested exceptions with `std::rethrow_if_nested`.

## Tests

The tests exercise the library's contracts at the level where failures are likely to appear: typed outcomes, composition, execution order, coroutine suspension, object lifetimes and compile-time validation.

```text
tests/
├── chain/
│   ├── composition.cpp
│   ├── expected_composition.cpp
│   ├── execution/
│   ├── failure/
│   │   └── messages/
│   ├── lifetime/
│   └── outcome/
├── compile/
├── integration/
│   └── task/
├── result/
├── task/
└── harness/
```

### Chain behavior

| Test | Contract |
|---|---|
| [composition.cpp](tests/chain/composition.cpp) | Nested and sibling chains preserve their execution order; a failure skips later children and keeps the active context. |
| [expected_composition.cpp](tests/chain/expected_composition.cpp) | Login workflow mixing native expected and custom results, nested tagged failures, recovery and native result conversion. |
| [execution/async_laziness.cpp](tests/chain/execution/async_laziness.cpp) | An async error arm keeps even a synchronous success path lazy; discarded chains do not execute. |
| [execution/async_segments.cpp](tests/chain/execution/async_segments.cpp) | Failures in synchronous prefixes, intermediate segments and suffixes stop the entire async workflow at the correct boundary. |
| [execution/expected_recovery.cpp](tests/chain/execution/expected_recovery.cpp) | Native transform, and_then, or_else, transform_error, value_or and error_or compose correctly inside stages. |
| [execution/expected_stages.cpp](tests/chain/execution/expected_stages.cpp) | Native and ryx stage outputs move through suspension; an early native failure skips a later custom async stage. |
| [execution/short_circuit.cpp](tests/chain/execution/short_circuit.cpp) | Lazy synchronous execution and first-failure short-circuiting, including void and async operations. |
| [execution/void_stages.cpp](tests/chain/execution/void_stages.cpp) | Void results pass no synthetic argument to their successor. |

### Failure metadata and propagation

| Test | Contract |
|---|---|
| [failure/context.cpp](tests/chain/failure/context.cpp) | Owned context, empty breadcrumb preservation, large context lists, parent-to-child ordering, contextless intermediate scopes and exclusion of successful child context. |
| [failure/routing.cpp](tests/chain/failure/routing.cpp) | Exact failure types and correct dispatch for individual operations. |
| [failure/terminal_parity.cpp](tests/chain/failure/terminal_parity.cpp) | Failure identity and metadata remain consistent across the supported execution terminals. |
| [failure/typed_causes.cpp](tests/chain/failure/typed_causes.cpp) | Five levels of typed causes, including the identity of a move-only underlying network error. |
| [failure/messages/metadata.cpp](tests/chain/failure/messages/metadata.cpp) | Compile-time tags and messages, equal object size/alignment with and without a message, and preserved context. |
| [failure/messages/per_stage.cpp](tests/chain/failure/messages/per_stage.cpp) | Each tagged stage carries its own optional message. |
| [failure/messages/async_lifetime.cpp](tests/chain/failure/messages/async_lifetime.cpp) | The message and failure remain valid through suspended handlers and async materialization. |
| [failure/sync_exceptions.cpp](tests/chain/failure/sync_exceptions.cpp) | Escaped exceptions propagate normally; a caught third-party exception can become an explicit failure. |
| [failure/async_exceptions.cpp](tests/chain/failure/async_exceptions.cpp) | Asynchronous stage and handler exceptions are rethrown when the terminal task is awaited. |

These tests are deliberately concerned with both typed causes and context. Replacing an error with a generic string or losing a breadcrumb at a composition boundary would break the contract even if the same status code still reached the caller.

### Lifetime and cancellation

| Test | Contract |
|---|---|
| [lifetime/async_child_borrows_parent_storage.cpp](tests/chain/lifetime/async_child_borrows_parent_storage.cpp) | An async child can borrow from its parent's intermediate storage throughout suspension. |
| [lifetime/cancellation.cpp](tests/chain/lifetime/cancellation.cpp) | Destroying an active suspended execution releases retained values and unregisters the test awaiter's waiter. |
| [lifetime/immovable_values.cpp](tests/chain/lifetime/immovable_values.cpp) | A sync prefix can create an immovable mutex before an async stage, and an async suffix can retain an immovable lifetime probe. |
| [lifetime/sync_match_borrows_storage.cpp](tests/chain/lifetime/sync_match_borrows_storage.cpp) | A synchronous handler can consume a view into earlier storage before that storage is destroyed. |
| [lifetime/terminal_arguments.cpp](tests/chain/lifetime/terminal_arguments.cpp) | Async success and error handlers retain their arguments through suspension; nested error handlers preserve context and support destruction while suspended. |

A failure result that has the correct type but contains a dangling reference is still a broken result. The lifetime tests check ownership and destruction explicitly.

The manual event in the harness allows a test to stop a coroutine at a known suspension point, inspect its live objects, resume it and inspect the objects again. The tests do not rely on real network calls or delays to determine when execution reached a boundary.

The context stress test constructs 4,096 numbered breadcrumbs and appends one more after composing another stage. It verifies all 4,097 entries in their original order, including ownership after the original source strings are cleared.

### Outcome and payload tests

| Test | Contract |
|---|---|
| [outcome/async_conversion.cpp](tests/chain/outcome/async_conversion.cpp) | Correct conversion to the inferred task/result type, lazy task conversion and skipped async suffix after sync failure. |
| [outcome/payload_forwarding.cpp](tests/chain/outcome/payload_forwarding.cpp) | Successful false, zero, negative zero, NaN, null pointers, empty strings, empty optionals, views and move-only payloads preserve their values. |
| [outcome/sync_terminals.cpp](tests/chain/outcome/sync_terminals.cpp) | Correct typed result deduction, nested outcome composition and success/error variants. |

### Result wrapper tests

| Test | Contract |
|---|---|
| [access.cpp](tests/result/access.cpp) | Value/error access, arrow access, fallback observers, void results and rvalue moves. |
| [construction.cpp](tests/result/construction.cpp) | Permissive payloads such as std::any preserve the intended branch; equal value/error types remain distinguishable. |
| [failed_value_access.cpp](tests/result/failed_value_access.cpp) | Checked access throws with the original tagged error in an exception-enabled build. |
| [monadic.cpp](tests/result/monadic.cpp) | Native/custom and_then and or_else, bypassed callback behavior, reference categories, move-only forwarding and void. |
| [transformation.cpp](tests/result/transformation.cpp) | Branch-specific transforms, direct immovable outputs, move-only values/errors, transformations to and from void, and distinct branch types. |

### Task tests

| Test | Contract |
|---|---|
| [ownership.cpp](tests/task/ownership.cpp) | Move assignment releases an earlier unstarted frame; dropping an unawaited task releases its capture. |
| [output_exceptions.cpp](tests/task/output_exceptions.cpp) | Output and escaped-exception lifetimes inside task storage. |
| [termination.cpp](tests/task/termination.cpp) | Awaiting a consumed task and explicit termination follow the expected termination path. |

A subprocess test verifies termination with a controlled terminate handler and expected process status. It doesn't intentionally terminate the entire test runner.

### Compile-time rejection tests

The [compile tests](tests/compile/) are negative tests. Compilation succeeding is a test failure. The test also checks the diagnostic, so a rejection caused by an unrelated syntax error doesn't satisfy the expected contract.

| Scenario | Expected diagnostic |
|---|---|
| Missing arm | `ryx match requires exactly one on arm per tag` |
| Unknown arm | `ryx match requires exactly one on arm per tag` |
| Duplicate arm | `ryx match requires exactly one on arm per tag` |
| Missing child arm | `ryx match requires exactly one on arm per tag` |
| Duplicate tag | `ryx requires unique tags across the chain` |
| Duplicate child tag | `ryx requires unique tags across the chain` |
| Duplicate sibling tag | `ryx requires unique tags across the chain` |
| Duplicate tag with different message | `ryx requires unique tags across the chain` |
| Different sync match return types | `ryx match arms must return the same type` |
| Different async match return types | `ryx match arms must return the same type` |
| Void stage accepting a value | `ryx callback after void takes no arguments` |
| Void match accepting a value | `ryx callback after void takes no arguments` |
| Wrong value-stage signature | `ryx callback must accept the previous value` |
| Wrong error-handler type | `ryx error handler must accept its tagged failure type` |
| Wrong message-bearing failure type | `ryx error handler must accept its tagged failure type` |
| Duplicate message | `ryx msg already set for stage` |
| Empty explicit message | `ryx msg must not be empty` |
| Message on untagged child | `ryx msg requires a tagged stage` |
| and_then changes the error type | `ryx and_then requires the same error type` |
| or_else changes the value type | `ryx or_else requires the same value type` |
| and_then returns a plain value | `ryx and_then requires a Result or std::expected` |
| or_else returns a plain value | `ryx or_else requires a Result or std::expected` |
| transform returns a reference | `ryx transform requires an object or void value` |

For example, this compiles:

```cpp
auto status = ryx::run<"FirstFailed">([] {
      return std::expected<int, bool>{42};
    })
    .next<"SecondFailed">([](int value) {
      return std::expected<int, int>{value + 1};
    })
    .match(
        [](int) { return 0; },
        ryx::on<"FirstFailed">([](const auto&) { return 1; }),
        ryx::on<"SecondFailed">([](const auto&) { return 2; }));
```

Removing the second error arm fails the build even if the second operation always succeeds in the current test input.

The check is against the declared static failure contract, not against which errors happened during one execution.

### Test harness

| Header | Purpose |
|---|---|
| [check.hpp](tests/harness/check.hpp) | Checks conditions and exact variant alternatives. |
| [check_throws.hpp](tests/harness/check_throws.hpp) | Checks the expected exception path. |
| [manual_event.hpp](tests/harness/manual_event.hpp) | Controlled suspension and resumption, with waiter deregistration on destruction. |
| [started_coroutine.hpp](tests/harness/started_coroutine.hpp) | An eagerly started test coroutine whose frame has an explicit owner. |
| [start_awaiting.hpp](tests/harness/start_awaiting.hpp) | Awaits tasks/chains and captures completion for assertions. |
| [lifetime_probe.hpp](tests/chain/lifetime/lifetime_probe.hpp) | Tracks live objects without allowing the probe to be copied or moved. |
| [resume_awaited.hpp](tests/chain/lifetime/resume_awaited.hpp) | Drives a manually suspended execution to completion. |

The compile-time rejection cases are in [match_arms.cpp](tests/compile/match_arms.cpp), [unique_tags.cpp](tests/compile/unique_tags.cpp), [callback_signatures.cpp](tests/compile/callback_signatures.cpp), [stage_messages.cpp](tests/compile/stage_messages.cpp) and [result_monadic.cpp](tests/compile/result_monadic.cpp).

### Integration tests

The [invoice integration test](tests/integration/invoice_request.cpp) constructs a request workflow with three operations:

```text
prepare
  -> async query
  -> publish
```

The query is a coroutine that waits for a manual event. Its failing path captures a nested exception in an expected-style error and propagates it through the child chain.

On failure, publication doesn't run. The output is:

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

The process exits with status 1. The integration check compares stdout, stderr and the exit code.

On success:

```text
executed prepare
executed query
resuming query
executed publish: 42 invoices
```

The process exits with status 0 and emits no error report.

The [mixed-exception-mode integration test](tests/integration/task/mixed_exception_modes.cpp) checks a task produced in a translation unit with exceptions disabled and consumed in an exception-enabled translation unit.

The tests live in [tests/](tests/); they exercise the source rather than maintaining a separate mock implementation of the library.


## Performance

The opening numbers are from an earlier benchmark run. The latest accepted-order measurement is 24.78 ns per event, 40.35 million events per second and 1.98 ns of reported overhead for direct matching. All figures in this section use the latest run unless explicitly identified as a separate compiler experiment.

**Should I use ryx if performance matters?** The measured overhead of direct matching ranges from 1.03 to 1.98 ns per event in the trading workload. The synchronous payment workflow adds 3.77 ns on success. The asynchronous payment success path adds 0.53 ns, with the same allocation count as handwritten C++.

Every number below includes chain construction, execution, outcome handling and destruction. The measured fast workflows use explicit failure values without attached messages or diagnostic context.

Hardware and build:

- Intel Core i7-1255U, GCC 16.1.0.
- C++23, `-O3 -DNDEBUG -fno-exceptions -fno-rtti`.
- 500,000 events or orders per sample, median of five samples for batch timing.

Manual checks and propagates each `std::expected`. Match directly dispatches the chain's outcome. Result materializes the generated `ryx::Result` before inspecting it.

### Trading

Decode a 24-byte binary quote, validate it, update the order book and make a risk-checked buy decision, on one thread and entirely in memory.

Time per event, in nanoseconds (parentheses show the measured delta from manual):

| Scenario | Manual | ryx match | ryx result |
|---|---:|---:|---:|
| Order accepted | 22.81 | 24.78 (+1.98) | 25.24 (+2.43) |
| No signal | 18.04 | 19.75 (+1.71) | 20.17 (+2.13) |
| Malformed packet | 6.25 | 7.28 (+1.03) | 8.98 (+2.72) |
| Risk rejected | 20.54 | 21.91 (+1.37) | 23.13 (+2.59) |

Throughput, millions of events per second:

| Scenario | Manual | ryx match | ryx result |
|---|---:|---:|---:|
| Order accepted | 43.85 | 40.35 | 39.62 |
| No signal | 55.45 | 50.64 | 49.58 |
| Malformed packet | 159.92 | 137.32 | 111.38 |
| Risk rejected | 48.69 | 45.64 | 43.23 |

Individual event measurements (ns, including clock reads):

| Scenario | Implementation | p50 | p99 | p99.9 | Max |
|---|---|---:|---:|---:|---:|
| Order accepted | Manual | 24 | 33 | 83 | 193972 |
| | ryx match | 26 | 35 | 49 | 24650 |
| | ryx result | 27 | 34 | 81 | 27161 |
| No signal | Manual | 22 | 31 | 36 | 180415 |
| | ryx match | 25 | 32 | 40 | 181074 |
| | ryx result | 25 | 32 | 44 | 169527 |
| Malformed packet | Manual | 12 | 19 | 29 | 171249 |
| | ryx match | 13 | 16 | 26 | 178054 |
| | ryx result | 14 | 21 | 43 | 16003 |
| Risk rejected | Manual | 23 | 33 | 118 | 13154 |
| | ryx match | 31 | 41 | 131 | 12631 |
| | ryx result | 30 | 40 | 147 | 21492 |

**Zero heap allocation calls and zero requested bytes per event**, across every trading scenario and implementation.

### Payments

Parse an order, validate it, apply bulk pricing and authorize payment, using integer cents.

Synchronous, nanoseconds per order:

| Scenario | Manual | ryx match | ryx result |
|---|---:|---:|---:|
| Success | 26.72 | 30.49 (+3.77) | 30.71 (+3.99) |
| Parse failure | 8.22 | 14.68 (+6.46) | 14.04 (+5.82) |
| Credit rejected | 26.66 | 30.68 (+4.02) | 30.60 (+3.94) |

All three implementations make zero heap allocations on every synchronous payment path.

Asynchronous, nanoseconds per order:

| Scenario | Manual | ryx match | ryx result |
|---|---:|---:|---:|
| Success | 54.34 | 54.86 (+0.53) | 53.87 (-0.46) |
| Parse failure | 32.89 | 33.94 (+1.06) | 34.46 (+1.57) |
| Credit rejected | 53.49 | 59.37 (+5.89) | 60.75 (+7.26) |

Asynchronous heap allocations per order (calls / requested bytes):

| Scenario | Manual | ryx match | ryx result |
|---|---:|---:|---:|
| Success | 3 / 264 B | 3 / 360 B | 3 / 488 B |
| Parse failure | 2 / 208 B | 2 / 304 B | 2 / 432 B |
| Credit rejected | 3 / 264 B | 3 / 360 B | 3 / 488 B |

All three use the same number of allocations. The additional storage requested by direct matching is 96 bytes per order; materializing the result adds 224 bytes over manual.

### Simulated service latency

The payment benchmark also simulates authorization delays using a blocking sleep on the calling thread. There is no network or external service involved. Median of three requests, milliseconds:

| Wait | Manual | ryx match | ryx result |
|---:|---:|---:|---:|
| 0 ms | 0.000099 | 0.000106 | 0.000136 |
| 10 ms | 10.139805 | 10.095909 | 10.165000 |
| 100 ms | 100.235997 | 100.122863 | 100.231891 |
| 300 ms | 300.079811 | 300.133544 | 300.095150 |
| 500 ms | 500.212943 | 500.290403 | 500.247923 |
| 1,000 ms | 1000.199539 | 1000.237581 | 1000.219873 |

All three complete the 500 ms operation in approximately 500 ms. The differences in the delayed rows include OS timer and wake-up jitter.

### Reading the numbers

I include absolute overhead because a percentage alone can give a misleading impression of how small these operations are. The synchronous payment parse-failure path adds 6.46 ns, or 78.6%, over a baseline of 8.22 ns. The accepted-order trading path adds 1.98 ns, or 8.67%.

Those costs are relevant if you're processing tens of millions of short operations per second. For workflows dominated by I/O or substantial computation, a few nanoseconds of error propagation are a tiny part of total latency. As a scale reference, adding 7 ns to a 500 ms operation would be an increase of 0.0000014%.

The batch and individual-event measurements are separate passes. The latter includes clock reads; its maximums include scheduling and measurement variability. The sub-nanosecond async result improvement in this run is a measured difference, not a general claim of speedup.

Allocation measurements count calls to the instrumented C++ allocation functions and the cumulative bytes requested, not peak memory. Context strings, application allocations and different capture or payload sizes can change those figures.


### What is actually being measured?

The trading and fast-payment workloads measure complete, small in-memory workflows. The timings are per event or order, not per individual `.next()` call.

The three implementations execute the same domain operations and produce the same business outcome. The difference is how each workflow propagates and consumes its errors.

A successful trading event traverses the complete path. A malformed input stops at decoding, a no-signal outcome stops at the corresponding decision, and risk rejection stops at the risk check. A short failure path has fewer instructions than the complete workflow, so even a small absolute difference can represent a large relative difference.

For the payment workflow, parsing, validation and pricing happen synchronously. The asynchronous version introduces a coroutine for payment authorization. The delayed variant replaces external service latency with a blocking sleep.

Timing includes constructing the workflow, performing the operations, selecting the terminal outcome and destroying the resulting state. It doesn't measure only an isolated iterator or a synthetic tag lookup.

### Absolute and relative overhead

These are the reported relative deltas from the latest batch run:

| Trading scenario | Match delta | Result delta |
|---|---:|---:|
| Order accepted | +8.67% | +10.67% |
| No signal | +9.49% | +11.84% |
| Malformed packet | +16.45% | +43.58% |
| Risk rejected | +6.69% | +12.63% |

| Synchronous payment scenario | Match delta | Result delta |
|---|---:|---:|
| Success | +14.1% | +14.9% |
| Parse failure | +78.6% | +70.9% |
| Credit rejected | +15.1% | +14.8% |

| Asynchronous payment scenario | Match delta | Result delta |
|---|---:|---:|
| Success | +1.0% | -0.9% |
| Parse failure | +3.2% | +4.8% |
| Credit rejected | +11.0% | +13.6% |

The relative deltas come from the benchmark's reported values before rounding the displayed nanoseconds. Subtracting two displayed values can differ from the reported delta by 0.01 ns.

The 43.58% result overhead on a malformed trading packet is an additional 2.72 ns on a 6.25 ns baseline. The 78.6% synchronous payment parse-failure overhead is 6.46 ns on an 8.22 ns baseline.

In a workload entirely composed of operations this small, those percentages describe a real throughput difference. An application spending hundreds of milliseconds on a service call has a very different baseline.

### Translating the numbers into CPU budget

I care about absolute time because it tells me whether I can afford the abstraction for a particular workload.

For accepted trading orders, direct matching adds 1.98 ns per event. Assuming that delta remained representative across a hypothetical workload, the cumulative added CPU time would be:

| Events | Additional CPU time at 1.98 ns/event |
|---:|---:|
| 1,000 | 1.98 µs |
| 100,000 | 0.198 ms |
| 1,000,000 | 1.98 ms |
| 10,000,000 | 19.8 ms |
| 40,000,000 | 79.2 ms |

At the measured throughput, a single thread processes roughly 40.35 million accepted-order events per second using match, versus 43.85 million with the manual implementation.

That is a real difference for a matching engine saturating one core with this exact workload. For an application doing far heavier work per operation, the relative cost is determined by that application's total processing time.

Using 7 ns as a scale reference rather than a universal overhead guarantee:

| Application operation | 7 ns as a proportion of its latency |
|---|---:|
| 100 ns | 7% |
| 1 µs | 0.7% |
| 100 µs | 0.007% |
| 1 ms | 0.0007% |
| 10 ms | 0.00007% |
| 100 ms | 0.000007% |
| 500 ms | 0.0000014% |

These are arithmetic illustrations. They are not measurements of additional application workloads.

### Batch latency versus individual latency

The batch benchmark amortizes timing overhead across 500,000 events. Its median of five batch samples is the figure used for throughput.

The individual-event benchmark performs a clock measurement around each event. Its p50, p99, p99.9 and maximum include the clock reads themselves.

For accepted orders, the latest run reports:

| Metric | Manual | Match | Result |
|---|---:|---:|---:|
| Batch ns/event | 22.81 | 24.78 | 25.24 |
| Individual p50 | 24 | 26 | 27 |
| Individual p99 | 33 | 35 | 34 |
| Individual p99.9 | 83 | 49 | 81 |
| Individual maximum | 193972 | 24650 | 27161 |

A p99 of 35 ns means 99% of the individually measured match events finished at or below that measured threshold. It does not mean the entire application has a 35 ns worst-case latency.

The maximum contains events that may have been interrupted or delayed by scheduling, CPU state changes or other measurement variability. The run's lower match maximum and p99.9 do not establish a general improvement in worst-case latency.

For a real-time or latency-sensitive system, the relevant question is whether repeated runs under representative load meet its required distribution and worst-case budget.

The risk-rejected path is also informative: its batch delta is 1.37 ns for match, while its individually measured p99 is 41 ns versus 33 ns for manual. The two measurement modes answer different questions.

### Why direct match can cost less than a materialized result

Direct matching constructs a concrete failure on the failed path and calls its typed handler immediately.

A materialized result constructs the combined expected containing either the success value or its generated error variant. A consumer then inspects that result and, when necessary, discriminates the active variant alternative.

For a malformed trading packet, the batch figures are:

```text
manual           6.25 ns
ryx match        7.28 ns
ryx result       8.98 ns
```

In this scenario, materialization takes 1.70 ns more than direct matching. This is a measured difference between complete implementations, not a separate isolated measurement of variant construction.

The extra result representation is also visible in the asynchronous payment allocation figures. Result mode requests 128 more bytes per order than direct matching in every measured async scenario.

The result terminal is useful when I need an owned result beyond the workflow. It is worth paying for that representation when the application needs it. If the terminal result is only going to be dispatched immediately, direct matching provides the shorter path.

This doesn't mean match is always faster in every build. The measured async success result is 0.46 ns below manual in this run, and the synchronous parse-failure result path is faster than match. Small differences can depend on the compiler's generated code and measurement variation.

### Coroutine allocations

The async payment workload performs ordinary coroutine authorization without any external service delay.

In the success and credit-rejected paths, all three implementations make three allocation calls:

```text
driver coroutine
workflow coroutine
authorization coroutine
```

The parse-failure path makes two allocation calls. The authorization coroutine is never started after parsing fails.

The measured allocation count is the same for manual, direct match and materialized result. Adding ryx does not introduce an additional allocation call in these measured cases.

Their requested sizes differ:

| Path | Match extra bytes over manual | Result extra bytes over manual | Result extra bytes over match |
|---|---:|---:|---:|
| Success | 96 | 224 | 128 |
| Parse failure | 96 | 224 | 128 |
| Credit rejected | 96 | 224 | 128 |

The executor retains typed stage storage, the chain, handler state and the coroutine promise. Materializing a result changes the terminal output type to the combined expected and failure variant, which can increase the required frame storage.

A larger coroutine frame can affect cache density and allocation traffic when a system has many concurrent in-flight operations.

Requested bytes are cumulative allocations for a measured order. They are not the maximum live memory, allocator overhead or a direct measurement of cache misses. Those require additional profiling.

For the successful async workload, my latest run measures:

```text
manual      54.34 ns   3 allocations   264 bytes
match       54.86 ns   3 allocations   360 bytes
result      53.87 ns   3 allocations   488 bytes
```

The 0.53 ns match delta is small, but the additional 96 bytes are still real allocation traffic. In a memory-constrained workload I would consider both latency and frame size, rather than using one as a substitute for the other.

### Service delay experiment

The no-wait variant reports:

```text
manual     0.000099 ms =  99 ns
match      0.000106 ms = 106 ns
result     0.000136 ms = 136 ns
```

This is a different experiment and timing method from the fast-payment batch. It measures a median of three requests per delay setting, including overhead outside the underlying operations.

The deltas from the delayed experiment are:

| Configured sleep | Match delta (ms) | Result delta (ms) |
|---:|---:|---:|
| 0 | +0.000007 | +0.000037 |
| 10 | -0.043896 | +0.025195 |
| 100 | -0.113134 | -0.004106 |
| 300 | +0.053733 | +0.015339 |
| 500 | +0.077460 | +0.034980 |
| 1,000 | +0.038042 | +0.020334 |

The signs vary because this test includes timer precision and OS wake-up jitter. A negative elapsed-time difference doesn't imply ryx makes a payment service or operating system timer faster.

The useful conclusion is the scale of the abstraction relative to the simulated service latency. All three modes take approximately the configured service delay.

### What contributes to the remaining overhead?

The implementation eliminates several costs before execution begins:

| Cost | How ryx addresses it |
|---|---|
| Dynamic callback collection | Stages are embedded typed members. |
| Per-stage type erasure | Callables retain their concrete type. |
| Runtime tag lookup | Tags are template parameters. |
| Runtime exhaustiveness checking | The compiler proves coverage. |
| Intermediate error union across child workflows | Failure routes are shared. |
| Extra coroutine at every child composition boundary | Nested stages share the outer executor. |
| Heap-backed storage for every synchronous stage | The sync executor uses normal C++ call lifetimes. |
| Eager merging of nested diagnostics | Context scopes link until a failure is collected. |

There is still work at runtime: invoking a domain operation, checking its result branch, preserving live objects, constructing the selected failure and producing the terminal output.

Direct calls permit the compiler to inline functions and perform scalar replacement of aggregates. Small state objects can live in registers or disappear entirely.

The compiler may retain additional moves, stack slots, register spills, non-inlined calls or variant discriminator handling. Which of those explains a particular nanosecond delta depends on the actual compiled workload.

I don't attribute an exact number of nanoseconds to each instruction without an assembly comparison and a hardware-counter measurement of that workload. The benchmark establishes the end-to-end cost; the source establishes the mechanisms that avoid additional work.

### Inspecting optimized machine code

Here is a minimal experiment on x86-64 with GCC 14.2, separate from the GCC 16.1 benchmark above. It demonstrates how the stage representation interacts with the optimizer.

Both implementations perform two fallible operations with unsigned integer results:

```cpp
using R = std::expected<unsigned, bool>;

static R first(unsigned x)
{
  if (x == 0) return std::unexpected(false);
  return x + 1;
}

static R second(unsigned x)
{
  if (x > 1000) return std::unexpected(true);
  return x * 2;
}
```

Manual:

```cpp
extern "C" __attribute__((noinline))
unsigned manual(unsigned x)
{
  auto a = first(x);
  if (!a) return 1;

  auto b = second(*a);
  if (!b) return 2;

  return *b;
}
```

ryx:

```cpp
extern "C" __attribute__((noinline))
unsigned tagged_lambda(unsigned x)
{
  return ryx::run<"A">([x] { return first(x); })
      .next<"B">([](unsigned y) { return second(y); })
      .match(
          [](unsigned value) { return value; },
          ryx::on<"A">([](const auto&) { return 1u; }),
          ryx::on<"B">([](const auto&) { return 2u; }));
}
```

Under `-O3 -DNDEBUG -fno-exceptions -fno-rtti`, the two functions produced the same instruction sequence in this experiment (addresses omitted, Intel syntax):

```asm
mov     eax, 1
test    edi, edi
je      done
add     edi, 1
mov     edx, 2
lea     eax, [rdi+rdi]
cmp     edi, 1001
cmovae  eax, edx
done:
ret
```

There is no allocation, dynamic dispatch, extra tag lookup, failure variant or retained chain object in that emitted function.

Changing the second stage to a function pointer:

```cpp
.next<"B">(second)
```

produced a direct call to `second` and additional return-state handling in this compiler run. The function pointer remained statically known, but the compiler chose not to inline the call.

That small example illustrates why I use conditional wording about optimized machine code. The library makes the stage and terminal types available to the compiler. Identical machine code is possible, but the optimizer decides which calls and state it can eliminate.

### Object layout experiment

Using the same x86-64 GCC 14.2 environment and the current headers, the following object sizes were observed:

| Object | sizeof |
|---|---:|
| Five-stage context-free chain with distinct stateless lambdas | 1 B |
| Single-stage chain capturing an unsigned integer | 4 B |
| Two-stage chain with a function pointer and otherwise empty callable | 8 B |
| Single-stage stateless chain with one context string | 40 B |
| `ryx::Failure<"A", bool>` | 32 B |
| Same failure with a compile-time message | 32 B |
| `ryx::task<int>` | 8 B |
| `ryx::task<int>::promise_type` | 24 B |
| Five-alternative variant of bool-cause failures | 40 B |
| `ryx::Result<unsigned, ...>` with that failure variant | 48 B |

These figures are from an object-layout experiment, not the payment allocation measurements. The coroutine promise is just one portion of a complete coroutine frame. The chain object is just the description of its callbacks.

They depend on the compiler, target ABI, payload types and standard library. The test suite includes layout equality checks for adding messages, rather than asserting that all platforms must have a particular byte size.


The full benchmark methodology and workloads are in [benchmarks/README.md](benchmarks/README.md).
