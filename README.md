# ryx

A header-only error handling library for C++23 built on `std::expected`. If you know Rust, `next` is propagation `?`, `ctx` works like `anyhow` context, and `match` gives you **exhaustive** matching that can return **any type** without requiring exceptions, RTTI, or manual boilerplate enums/classes.


It allows existing functions keep returning standard std::expected<T, E> (I'll explain below my issues with it) while the compiler automatically synthesizes the combined failure contract from the pipeline itself. You can keep using `.transform()`, `.and_then()`, `.or_else()`, `.transform_error()`, `.value()`, etc anywhere in the codebase:

```cpp
// The first stage returns std::expected<std::string, DbError>. The second receives the email string.
return ryx::run<"UserLookupFailed">([] {
  return find_user(42).transform([](const User& user) {
    return user.email;
  });
})
.next<"EmailFailed">(send_email);
```

When you plug those functions into a workflow, ryx chains steps with different error types into one lazy pipeline.

The first failure short-circuits everything after it and arrives tagged (e.g. `<"NetworkFailedDatabaseRead">`) with the exact step that produced it.

It builds the combined error union automatically at compile time. `.match()` forces you to **handle every single failure** tag from every nested layer, together with the success payload, in one place. If a teammate adds a new fallible (i.e: `.next<"CacheFailed">(...)`) step three layers deep, every caller's `.match()` stops compiling until that new failure mode is explicitly handled.

Tags are unique ad-hoc error types created on demand, so you **never have to write boilerplate enums/classes or throw exceptions** just to identify and propagate the failures of a workflow. Each tag is unique within the composed chain, regardless of nesting.

No stage executes when you chain `.next()` calls. The compiler nests template structs (`Stage<Stage<Start, Op1>, Op2>`).

Every tagged step takes the previous step's success value (or no arguments after void), returns a `std::expected<T, E>` or `ryx::Result<T, E>` directly or through a task, and gets a compile-time string tag (`<"ReadFailed">`).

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
        .ctx("authenticating user"); // this is for devs (typed context, not limited to text)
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
            // err.cause is OrderError; err.msg() is static; err.ctx is an owned tuple
            return err.cause == OrderError::insufficient_funds ? 402 : 422;
        })
    );
}
```

Every chain **preserves the original typed cause regardless of nesting depth**, complete with **context breadcrumbs** from its active parent and child scopes.

Context can be a request ID, an error code, a source location, a string or an entire struct (anything). Only when a step actually fails does the library assemble the active context into an owned, heterogeneous `std::tuple`. A context-free failure has an empty tuple that requires no diagnostic allocation or additional payload storage for the small scalar causes used in the benchmarks.

**Matching** is checked at **compile time:** a missing arm, misspelled tag, or duplicates fails the build.

Sync functions and coroutines compose in the same chain seamlessly, meaning **sync upgrades on async auto if any link in the chain is async.**

The synchronous executor uses ordinary typed calls and branches (`if (!res) ...`). A context-free chain of stateless lambdas can occupy a single byte; the optimizer can inline the entire execution into the caller. The synchronous benchmark workflows make zero heap allocations. If any stage or match arm returns a `ryx::task<T>`, the chain promotes into one flattened executor coroutine, the actual asynchronous operations still own their task frames.

Extremely, and I mean extremely high perf. Bare-metal execution with single-digit nanoseconds of measured overhead:

A full in-memory trading workflow in bench (decode a binary quote, validate it, update the order book and run a risk check) executes in `25.04 ns` per accepted event (`39.94 million` events per second on a single thread), adding **`3.36 ns` over hand-written `std::expected` checks and just `0.28 ns` over the equivalent hand-written tagged failure representation.** Those are medians of measured batch averages from the reference GCC 16.1 run on an Intel Core i7-1255U.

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
    // an exception outside this hierarchy escapes this handler
    return 1;
  }
}
```

Catching specific types handles the known failure set. A dependency can introduce a new exception without changing the signature or forcing its callers to revisit their handlers.

**Tags.** `<"ReadFailed">` is a tag. It names the step that can fail and is written inline, so it needs no class, enum or declaration. Two steps can return the same error type and the tag still tells you which one failed. In Rust, composing heterogeneous errors into a typed, exhaustive result calls for a common error type and conversions into it. Ryx generates that failure type directly from your tags.

**Exhaustive.** `.match()` takes a success handler and one `ryx::on<"Tag">` handler for every tag in the chain, nested chains included, in any order. A tag with no handler, a handler for a tag that isn't in the chain (a typo included) and a tag declared twice are compile errors. Adding a new tagged step to a chain later breaks every exhaustive match over it at compile time until the new failure is handled.

I have problems with exceptions and with `std::expected`, and I break both down in [Why I made this](#why-i-made-this). 

## Table of contents

- [Overview](#overview)
- [Why I made this](#why-i-made-this)
  - [Exceptions](#exceptions)
  - [Existing approaches](#existing-approaches)
  - [std::expected](#stdexpected)
  - [Where the contract lives](#where-the-contract-lives)
  - [Why laziness is part of the API](#why-laziness-is-part-of-the-api)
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
- [Putting it together](#putting-it-together)
  - [A complete executable: reading a port](#a-complete-executable-reading-a-port)
  - [Building reusable workflows](#building-reusable-workflows)
  - [Using structured diagnostics](#using-structured-diagnostics)
  - [Retrying an operation](#retrying-an-operation)
  - [Recovery versus propagation](#recovery-versus-propagation)
  - [Side effects and transactions](#side-effects-and-transactions)
  - [Asynchronous orchestration](#asynchronous-orchestration)
  - [Returning stable errors to another component](#returning-stable-errors-to-another-component)
- [API reference](#api-reference)
  - [Chain operations](#chain-operations)
  - [Result operations](#result-operations)
  - [Failure and task operations](#failure-and-task-operations)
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
  - [What is actually being measured?](#what-is-actually-being-measured)
  - [Trading](#trading)
  - [Payments](#payments)
  - [Absolute and relative overhead](#absolute-and-relative-overhead)
  - [Translating the numbers into CPU budget](#translating-the-numbers-into-cpu-budget)
  - [Batch latency versus individual latency](#batch-latency-versus-individual-latency)
  - [Why direct match can cost less than a materialized result](#why-direct-match-can-cost-less-than-a-materialized-result)
  - [Coroutine allocations](#coroutine-allocations)
  - [Simulated service latency](#simulated-service-latency)
  - [Context benchmark](#context-benchmark)
  - [Async terminal storage](#async-terminal-storage)
  - [What contributes to the remaining overhead?](#what-contributes-to-the-remaining-overhead)
  - [Inspecting optimized machine code](#inspecting-optimized-machine-code)
  - [Object layout experiment](#object-layout-experiment)
  - [Reproducing the measurements](#reproducing-the-measurements)
- [License](#license)

## Why I made this

### Exceptions

I want to look at a function's signature and know what can go wrong. I want to know exactly where a failure came from, keep its original cause and handle it once where I can actually decide what to do about it.

With exceptions, `Config load(const Path& path)` tells me what I get on success. To find out what I need to catch, I have to inspect the implementation and its dependencies. A dependency can introduce a new exception type without changing the function's signature. Every caller still compiles.

Consider a database query failing because of a network timeout. The database wrapper catches it, logs it and rethrows. The repository does the same, followed by the service and the request handler. I now have four reports for one failure. If any layer replaces the exception without preserving the original, I lose the reason the query failed.

I would rather propagate that failure through all four layers, attach the context of each layer and let the request handler produce a single structured report. The original cause should remain available to the code handling it.

There is also the cost of throwing: finding a handler and unwinding the stack. For expected failures such as invalid input, rejected orders, unavailable resources or insufficient funds, I want ordinary control flow and typed return values.

### Existing approaches

There are already several good approaches to explicit error handling in C++.

Abseil's `Status` and `StatusOr<T>` establish a common status representation for APIs. That's good when a system wants a shared error vocabulary across components.

Boost.Outcome provides typed results and TRY macros for propagating failures without writing an explicit check and early return at every step.

Plain expected also gives me a solid value/error representation without relying on a separate library.

The thing is, I wanted to retain the standard result types of the individual operations and derive a new, exhaustive failure contract for each composed workflow. The composition boundary, including the origin of each failure and its active diagnostic context, is the part this library addresses.

### std::expected

C++23 finally gives me a standard way to return those values.

```cpp
std::expected<Config, JsonError> parse_config(std::string_view text);
```

The signature tells me what error to expect. I get standard operations to transform a value, recover from a failure, compose another expected; and so on.

My problem starts at composition. If reading the file returns `IoError`, parsing it returns `JsonError`, and connecting returns `NetError`, I have to invent a `StartupError` type, decide how to distinguish its alternatives and translate every error into it.

Every workflow that combines those functions needs to solve the same problem. Every parent workflow that calls it has to decide how to represent its failures, too.

Even if all the functions return `std::error_code`, the operation matters. A permission error while opening configuration and a permission error while writing a credential should be handled differently.

I wanted to keep `std::expected` as the result type of individual functions and have the compiler derive the workflow's failure contract directly from the calls that make up the workflow.

That's why ryx exists.

### Where the contract lives

Consider a function that reads a file and returns `std::expected<std::string, IoError>`. The I/O failure type is a sensible contract for that function. The function knows which OS operation failed and what error it returned. It has no way of knowing whether its caller was opening a database configuration, reading a TLS certificate or importing a document.

If I make the I/O function return a giant application-wide error enum, every new consumer brings its own vocabulary into that low-level component. If I make it return `std::string`, the code that receives an error has to reconstruct the distinction between a missing file and a permission failure from text.

I want to keep the small, meaningful error type at the operation. The workflow is where I can identify which call failed:

```cpp
auto initialize_tls()
{
  return ryx::run<"CertificateReadFailed">(read_certificate)
      .next<"CertificateParseFailed">(parse_certificate)
      .next<"PrivateKeyReadFailed">(read_private_key_for_certificate)
      .next<"PrivateKeyParseFailed">(parse_private_key);
}
```

The two reads can return the same I/O type. A failure opening the private key must still be distinguishable from a certificate-read failure. A certificate parser also has no reason to return anything from the filesystem error taxonomy.

A tag identifies the operation in the larger expression; its cause remains the low-level error. The terminal decides whether the failure means a retry, a public status, a log entry or an early return to another component.

The boundary with the information to make that decision receives the whole typed failure, including the original cause.

An application can expose that complete failure contract across an internal composition boundary. A stable external API can use a match to deliberately translate it into a smaller public error type. Both stay type-checked. That freedom was a central requirement for me: a library that composes errors ought to let the architect choose where the error abstraction boundary belongs.

### Why laziness is part of the API

If a chain executed each operation when I appended it, composition would already have lost the point at which an enclosing workflow needs to install its context and handlers. A child chain would have to execute before the parent knew whether the child was reached.

With a lazy chain, I can return a reusable operation description from an ordinary function. The parent may extend its context, add another stage or choose an async terminal. Execution begins at the terminal. The same rule allows a synchronous validation failure to prevent even the creation of a later authorization coroutine.

This also keeps the control flow legible. I can inspect a function returning a chain and see its sequence and error vocabulary without reading through a series of early-return conversions. In a debugger or profiler the implementation still consists of ordinary typed C++ functions and branches.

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

For an installed CMake package:

```cmake
find_package(ryx CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE ryx::ryx)
```

The interface target requests C++23 and exposes the include directory. It doesn't impose the repository's standalone warning, sanitizer, exception or RTTI settings on your application. There is no shared library or runtime service to install. The compiler needs language support for explicit object parameters, class-type non-type template parameters and coroutines, plus a standard library with C++23 expected monadic operations.

The source is licensed under [Apache 2.0](LICENSE).

## API at a glance

| API | Purpose |
|---|---|
| `ryx::run<"Tag">(fn)` | Start a chain with a fallible operation. |
| `.next<"Tag">(fn)` | Pass the previous success value into another fallible operation. |
| `.next(fn)` | Compose another chain, merging its failure contract. |
| `.msg<"Text">()` | Attach a compile-time message to the latest tagged operation. |
| `.ctx(value)` | Attach owned typed context to the whole chain. |
| `.ctx<"text">()` | Attach compile-time text, materialized as an owned string on failure. |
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
| `anyhow::Context` | `.ctx(value)` | Owned typed fields from the active workflow scopes. |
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

When the function is known at compile time, I can bind it as a template argument:

```cpp
auto plan = ryx::run<"ReadFailed", read_settings>()
    .next<"ParseFailed", parse_port>();
```

The template form stores no function pointer. Prefer it for named functions known at compile time, especially in async chains where callable storage can occupy coroutine frame space. The argument form accepts named functions too; the optimizer can eliminate their pointer storage when the target is known. Use it for capturing lambdas, stateful callables and runtime-selected functions. Both forms retain the same tags, payload types and execution semantics.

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

If I write `make_reader(path)` as the argument to `ryx::run`, that factory is evaluated when constructing the chain. Likewise, capture initialization and `.ctx()` field ownership happen while building the plan.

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

The result's monadic operations follow expected semantics. The chain's `.next<"Tag">(fn)` permits different error types at different stages.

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
| `failure.ctx` | Owned heterogeneous tuple of the active context fields; `std::tuple<>` when absent. |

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

Each operation accepts at most one message. An explicit message must be non-empty. A child chain already has its own tags and messages, so attaching a message directly to an untagged child is rejected.

### Context

An error message is static. Context describes the actual invocation of the workflow. I can use a single compiled operation to handle a thousand different requests and attach the details of each request at its entry point.

```cpp
struct RequestMetadata
{
  std::uint64_t id;
};

struct RetryMetadata
{
  int attempt;
};

auto load_invoice(std::uint64_t id, int attempt)
{
  return ryx::run<"InvoiceReadFailed">([id] {
        return read_invoice(id);
      })
      .msg<"Could not load invoice">()
      .ctx("loading invoice")
      .ctx(RequestMetadata{id})
      .ctx(RetryMetadata{attempt})
      .ctx(std::source_location::current());
}
```

The failure's context type is inferred as:

```cpp
std::tuple<
    std::string,
    RequestMetadata,
    RetryMetadata,
    std::source_location>
```

There is no text conversion for the numeric ID or the source location. The handler receives the objects themselves.

```cpp
ryx::on<"InvoiceReadFailed">([](const auto& failure) {
  const auto& [operation, request, retry, source] = failure.ctx;

  std::println("{} [{}]", failure.msg(), failure.tag());
  std::println("operation: {}", operation);
  std::println("request_id: {}", request.id);
  std::println("attempt: {}", retry.attempt);
  std::println("source: {}:{}", source.file_name(), source.line());

  return 503;
})
```

#### Scope

Context belongs to the chain on which it is declared. The position of a `.ctx()` call between stages doesn't limit it to the preceding stage.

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

Both failures receive `std::tuple<std::string, std::string>`. The first entry is the action and the second is the filename. If a child chain needs additional context, attach it inside the child.

```cpp
auto read_settings_chain(std::string path)
{
  return ryx::run<"ReadSettingsFailed">([path] {
        return read_file(path);
      })
      .ctx(std::move(path));
}

auto startup(std::string path)
{
  return ryx::run<"InitializeFailed">(initialize)
      .next([path = std::move(path)] {
        return read_settings_chain(path);
      })
      .next<"ParseSettingsFailed">(parse_port)
      .ctx("starting client");
}
```

| Failure | Context |
|---|---|
| `InitializeFailed` | `("starting client")` |
| `ReadSettingsFailed` | `("starting client", path)` |
| `ParseSettingsFailed` | `("starting client")` |

After the read child finishes successfully, its context is no longer part of the diagnostic scope of the subsequent parse operation.

If I need the path on every failure, I attach it to the startup chain instead. Context placement is an architectural decision about which operation owns a piece of diagnostic information.

#### Ownership and supported field types

Ordinary context values are decayed and stored by value. Lvalues are copied when the field type permits copying. Rvalues can transfer ownership into the chain. Text is treated specially to preserve the characters even if the original buffer disappears.

| Expression | Field in the public failure |
|---|---|
| `.ctx("starting client")` | `std::string` |
| `.ctx<"starting client">()` | `std::string` |
| `.ctx(std::string_view(path))` | `std::string` |
| `.ctx(path)` where `path` is a string | `std::string` |
| `.ctx(42)` | `int` |
| `.ctx(RequestMetadata{17})` | `RequestMetadata` |
| `.ctx(std::make_error_code(std::errc::io_error))` | `std::error_code` |
| `.ctx(std::source_location::current())` | `std::source_location` |
| `.ctx(std::move(owner))` | The decayed owner type |
| `.ctx(std::ref(object))` | `std::reference_wrapper<T>` |
| `.ctx(std::move(fields))` where `fields` is a vector | The vector type as one tuple field |

The type must support the construction and movement required by the chain. A pointer or reference wrapper owns its own value, but the referred-to object remains the application's responsibility. A null or unterminated C-string pointer is not valid text input.

```cpp
std::string operation = "original";
auto pending = ryx::run<"LookupFailed">(lookup)
    .ctx(std::string_view(operation));

operation.clear();

// LookupFailed still contains the original string if the operation fails.
ryx::Result result = std::move(pending);
```

Character arrays up to 64 bytes, including any terminator, are snapshotted inline. Their owning failure strings are constructed only if the workflow fails. Text supplied as a pointer, string view or larger character array is converted to owned string storage during construction.

Use `.ctx<"starting client">()` for constant text. The characters are encoded in the type, with no runtime character capture or string allocation on success. On failure, the field is an owned `std::string`, in the same tuple position as with `.ctx(value)`. Mix both forms in the same chain:

```cpp
auto pending = ryx::run<"LookupFailed">(lookup)
    .ctx<"opening database">()
    .ctx(request_id);
```

The length of a runtime string and the storage requirements of arbitrary fields still determine whether building a plan allocates.

#### Accessing fields

Use the tuple interface. A structured binding is convenient for a handler with a known context contract. A shared handler can use `std::apply` to reach every field.

```cpp
const auto& request = std::get<1>(failure.ctx);
const auto& source = std::get<3>(failure.ctx);
```

`std::get<T>` works if T occurs exactly once. Two context fields of identical type are perfectly valid; identify those fields by index.

```cpp
auto plan = ryx::run<"Failed">(operation)
    .ctx("request")
    .ctx("storage");
```

Both strings remain in order. The type is `std::tuple<std::string, std::string>`.

The context itself participates in the failure type:

```cpp
using Context = std::tuple<std::string, RequestMetadata>;
using Fault =
    ryx::Failure<"InvoiceReadFailed", InvoiceError,
                 "Could not load invoice", Context>;
```

I can name that exact type for a specific handler, or use `const auto&` for a callback shared across scopes. Adding a parent context changes the type of each failure exposed to the parent terminal, which is why generic handlers are useful when a child is reused.

#### Dynamic breadcrumbs

A chain's context arity is fixed in its type. A runtime-sized collection of diagnostic fields belongs in a collection attached as one context value.

```cpp
std::vector<std::string> visited_nodes = collect_visited_nodes();

auto plan = ryx::run<"TraversalFailed">(traverse)
    .ctx(std::move(visited_nodes))
    .ctx("resolving dependency graph");
```

The first element of the failure's tuple is the vector, and the second is the string. The context implementation does not build thousands of template stages from runtime data. It supports a single vector containing thousands of elements, and can transfer that vector's storage into the failure.

#### Cost

Context-free failure objects have an empty tuple member declared with `[[no_unique_address]]`. The structured-context test statically verifies that a failure with an `std::errc` cause has the same size as the cause itself and remains trivially destructible.

A chain with context has to own its fields. On the failure path the executor constructs the public context tuple once, moving owned fields from the active scopes into it. The synchronous success path does not construct that failure tuple at all. A context field such as a dynamically allocated string or a captured stack trace can incur its own cost before execution starts.

I keep context out of an extremely tight loop unless I need it there. A service handling requests has an entirely different latency and diagnostic budget. Its request ID and source location can be more useful than an extra integer status printed at every layer.

### Rendering a failure

ryx leaves the format and destination of diagnostics to the application. A text-only failure is straightforward to render:

```cpp
auto report = [](const auto& failure) {
  std::println("{} [{}]", failure.msg(), failure.tag());

  std::apply([](const auto&... fields) {
    (std::println("  context: {}", fields), ...);
  }, failure.ctx);

  std::println("  cause: {}",
      std::make_error_code(failure.cause).message());

  return 1;
};
```

This particular renderer expects formattable context fields and an `std::errc` cause. A structured renderer can overload an emitter for the actual field types, as shown in [Using structured diagnostics](#using-structured-diagnostics). That gives a request ID its numeric representation instead of converting it to a sentence before propagating the failure.

A message is optional; `failure.msg()` is an empty string view when none was specified. A logging adapter can fall back to the tag or to the application's domain error description.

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

The workflow adds its own diagnostic information, which a boundary renderer can print as:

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

The optional message is defined per operation and can be used for user-facing display when appropriate. Context contains application diagnostics and may include sensitive information.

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

The library doesn't assign severity, redact secrets or automatically emit logs. Keep credentials, raw authorization headers and other sensitive input out of context fields.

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

The handler for a tag receives the precise `Failure<Tag, E, Message, Context>` type, including the tuple of context fields active at the failing stage. It can be declared explicitly:

```cpp
using ReadFault =
    ryx::Failure<"ReadFailed", IoError, "Unable to read configuration",
                 std::tuple<std::string>>;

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
        ryx::Failure<"ReadFailed", IoError, "Unable to read configuration",
                     std::tuple<std::string>>,
        ryx::Failure<"ParseFailed", JsonError, "",
                     std::tuple<std::string>>>>;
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
- Context owns text and decayed values; explicitly borrowed fields such as reference wrappers still require a valid referent.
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

## Putting it together

### A complete executable: reading a port

The library is small enough to demonstrate its entire synchronous contract with a real program. This example consumes a configuration file containing a port number, distinguishes a filesystem failure from a formatting or range error, and reports the operation that failed.

The domain functions return native expected. They don't include any ryx types.

```cpp
#include <ryx/ryx.hpp>

#include <charconv>
#include <cstdio>
#include <expected>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>

enum class FileError
{
  open_failed,
  read_failed
};

enum class PortError
{
  invalid_number,
  out_of_range
};

std::expected<std::string, FileError> read_file(const std::string& path)
{
  std::ifstream input(path);

  if (!input) {
    return std::unexpected(FileError::open_failed);
  }

  std::string text((std::istreambuf_iterator<char>(input)), {});

  if (input.bad()) {
    return std::unexpected(FileError::read_failed);
  }

  return text;
}

std::expected<int, PortError> parse_port(std::string_view text)
{
  if (text.ends_with('\n')) {
    text.remove_suffix(1);
  }

  int port = 0;
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), port);

  if (error == std::errc::result_out_of_range) {
    return std::unexpected(PortError::out_of_range);
  }

  if (error != std::errc{} || end != text.data() + text.size()) {
    return std::unexpected(PortError::invalid_number);
  }

  if (port < 1 || port > 65535) {
    return std::unexpected(PortError::out_of_range);
  }

  return port;
}

auto load_port(std::string path)
{
  return ryx::run<"ConfigReadFailed">([path] {
        return read_file(path);
      })
      .msg<"Could not read configuration">()
      .next<"PortParseFailed">(parse_port)
      .msg<"Invalid port">()
      .ctx(std::move(path));
}

int main(int argc, char** argv)
{
  if (argc != 2) {
    std::fprintf(stderr, "usage: client-config PATH\n");
    return 64;
  }

  return load_port(argv[1]).match(
      [](int port) {
        std::printf("port: %d\n", port);
        return 0;
      },
      ryx::on<"ConfigReadFailed">([](const auto& fault) {
        const auto& [path] = fault.ctx;
        const char* reason =
            fault.cause == FileError::open_failed
                ? "unable to open file"
                : "unable to read file";

        std::fprintf(stderr, "[%s] %s: %s\n",
                     fault.tag().data(), path.c_str(), reason);
        return 74;
      }),
      ryx::on<"PortParseFailed">([](const auto& fault) {
        const auto& [path] = fault.ctx;
        const char* reason =
            fault.cause == PortError::out_of_range
                ? "port outside 1..65535"
                : "expected a decimal integer";

        std::fprintf(stderr, "[%s] %s: %s\n",
                     fault.tag().data(), path.c_str(), reason);
        return 65;
      }));
}
```

Give it a file containing `8080` and it prints:

```text
port: 8080
```

A file containing `70000` produces:

```text
[PortParseFailed] client.conf: port outside 1..65535
```

A missing file produces:

```text
[ConfigReadFailed] client.conf: unable to open file
```

The entry point decides how each condition should be translated into a process exit code. The functions responsible for file access and parsing remain usable by another consumer with a different policy.

If I later add a connection step to `load_port`, the existing match needs a corresponding connection-failure arm. I can keep the original two arms intact.

### Building reusable workflows

A workflow is an ordinary function that returns a chain by value.

Suppose I have an endpoint that has to authenticate a request, look up a resource, and produce a result. Authentication is also used by several other endpoints. I want its implementations to remain independently reusable.

```cpp
auto authenticate(std::string header)
{
  return ryx::run<"TokenMalformed">([header = std::move(header)] {
        return parse_token(header);
      })
      .next<"SignatureRejected">(verify_signature)
      .next<"AccountLookupFailed">(load_account)
      .ctx("authenticating request");
}

auto load_resource(Request request)
{
  return ryx::run<"RequestInvalid">([request] {
        return validate_request(request);
      })
      .next([](const ValidRequest& valid) {
        return authenticate(valid.authorization);
      })
      .next<"PermissionDenied">([resource = request.resource](Account& account) {
        return authorize_resource(account, resource);
      })
      .next<"ResourceLookupFailed">(read_resource)
      .ctx(RequestId{request.id});
}
```

The child runs only after validation succeeds. Its three failure tags are visible at the outer boundary. The resource workflow also contributes its own tags, making six possible failure alternatives.

An error from `load_account` carries the original account error, `RequestId` from the parent and the action text from authentication. An error from `read_resource` carries the request ID only.

The authentication workflow can also be executed independently by an endpoint that doesn't need a resource lookup. Its failure set is then its own three tags and its context contains just the authentication scope.

There are two possible ways to integrate a library-level operation that is already implemented as a workflow:

- Return the chain, so the parent can compose it with `.next(fn)` and transparently inherit its failure contract.
- Execute it within the library and return a stable public error type, so the caller can treat it as a tagged operation.

The latter is appropriate for interfaces intended to conceal implementation detail. It also means changes to internal tags need not change every external caller. The library supports both styles through its normal terminal and stage interfaces.

### Using structured diagnostics

Suppose an application receives a storage error with an operation, a request ID and the retry attempt.

```cpp
struct RequestId
{
  std::uint64_t value;
};

struct Attempt
{
  unsigned value;
};

struct StorageError
{
  std::error_code code;
  std::string object;
};

std::expected<Record, StorageError> read_record(std::string_view key);

auto load_record(std::string key, RequestId id, Attempt attempt)
{
  return ryx::run<"RecordReadFailed">([key = std::move(key)] {
        return read_record(key);
      })
      .msg<"Record unavailable">()
      .ctx(id)
      .ctx("loading record")
      .ctx(attempt);
}
```

A logging adapter can overload the field encoder. The overloads below use an output stream so they can be demonstrated without choosing a particular JSON or tracing library. In production I'd use the corresponding structured fields of my actual telemetry API.

```cpp
void emit(std::ostream& out, const RequestId& id)
{
  out << "request_id=" << id.value << '\n';
}

void emit(std::ostream& out, const Attempt& attempt)
{
  out << "attempt=" << attempt.value << '\n';
}

void emit(std::ostream& out, const std::string& action)
{
  out << "action=" << action << '\n';
}

void emit(std::ostream& out, const StorageError& cause)
{
  out << "cause_category=" << cause.code.category().name() << '\n';
  out << "cause_value=" << cause.code.value() << '\n';
  out << "object=" << cause.object << '\n';
}

template <class Failure>
void report(std::ostream& out, const Failure& failure)
{
  out << "tag=" << failure.tag() << '\n';
  out << "message=" << failure.msg() << '\n';

  std::apply([&](const auto&... values) {
    (emit(out, values), ...);
  }, failure.ctx);

  emit(out, failure.cause);
}
```

```cpp
int status = load_record("invoices/91", RequestId{91}, Attempt{2}).match(
    [](const Record&) { return 200; },
    ryx::on<"RecordReadFailed">([](const auto& failure) {
      report(std::cerr, failure);
      return 503;
    }));
```

The cause retains the error code's category and numeric value. The request ID remains an integer inside the failure until the renderer consumes it. I can use that ID as a correlation field across multiple operations without parsing or reconstructing it from context text.

An application with several unrelated causes can use the same generic reporter if it implements the necessary `emit` overloads. The compiler instantiates the renderer against each concrete failure type, so missing field support becomes a compile error.

The reporter runs once, in the selected error arm. Nested functions are free to propagate their original errors without emitting redundant reports.

### Retrying an operation

The chain stops when an operation returns an error. A retry policy belongs inside the stage (or at an explicit outer orchestration boundary).

For an idempotent operation, I can inspect its native error and retry only those failures that warrant it.

```cpp
enum class FetchError
{
  timeout,
  permission_denied,
  not_found
};

std::expected<Record, FetchError> fetch(std::string_view key);

std::expected<Record, FetchError>
fetch_with_retry(std::string_view key, unsigned attempts)
{
  auto last = fetch(key);

  for (unsigned retry = 1; retry < attempts && !last; ++retry) {
    if (last.error() != FetchError::timeout) {
      return last;
    }

    last = fetch(key);
  }

  return last;
}
```

```cpp
auto workflow(std::string key)
{
  return ryx::run<"FetchFailed">([key = std::move(key)] {
        return fetch_with_retry(key, 3);
      })
      .next<"DecodeFailed">(decode_record);
}
```

After a successful retry, decoding executes normally. If fetching exhausts its attempts, the chain reports `FetchFailed` with the final typed cause. If I need to retain attempt history, I make that part of the error object returned by `fetch_with_retry`.

A retry involving async I/O uses an ordinary coroutine that implements the retry loop and awaits both the operation and any backoff. The final stage return type remains `ryx::task<std::expected<T, E>>`, so nothing else in the composition has to change.

I keep the retry policy close to the operation that understands whether it is safe to repeat. The chain itself can't infer whether a payment was committed before its connection failed.

### Recovery versus propagation

Consider a configuration read with a highly specific recoverable condition. I want the absence of a file to mean use a default configuration, but I want malformed content to remain a failure.

```cpp
std::expected<Config, ConfigError> load_config()
{
  return read_primary_config().or_else(
      [](ConfigError error) -> std::expected<Config, ConfigError> {
        if (error == ConfigError::not_found) {
          return default_config();
        }

        return std::unexpected(error);
      });
}

auto startup()
{
  return ryx::run<"ConfigurationFailed">(load_config)
      .next<"ListenerFailed">(open_listener);
}
```

This is a local recovery. It turns a recoverable read condition into a value, and the listener can still be opened.

A match returning a default value is a terminal recovery. Its return value belongs to the caller; the chain has already stopped and doesn't execute its remaining stages. I use the two forms according to whether the result needs to reenter the pipeline.

### Side effects and transactions

Short-circuiting controls execution after failure. Work performed by earlier stages remains performed, including changes to external systems.

For example, the trading benchmark updates the order book before evaluating the risk limit. If risk rejects the request, the updated book remains updated. This is part of the domain workflow, and all five benchmark implementations preserve the same behavior.

For a workflow that must commit atomically, I let the domain implement transaction lifetime explicitly.

```cpp
auto persist(Order order)
{
  return ryx::run<"BeginFailed">(begin_transaction)
      .next<"WriteFailed">([order = std::move(order)](Transaction& tx)
          -> std::expected<std::reference_wrapper<Transaction>, DbError> {
        auto written = tx.write(order);

        if (!written) {
          return std::unexpected(written.error());
        }

        return std::ref(tx);
      })
      .next<"CommitFailed">([](std::reference_wrapper<Transaction> tx) {
        return tx.get().commit();
      });
}
```

This assumes `Transaction` owns an active transaction and rolls it back on destruction if commit did not succeed. The reference wrapper is valid during the remainder of the workflow because the earlier result stays alive. The success payload of commit and the terminal output must not contain a dangling reference into that transaction.

If writing fails, commit is skipped and the transaction is destroyed. If commit fails, the transaction's own RAII policy determines the cleanup. ryx doesn't know what rolling back a database, device or file means.

### Asynchronous orchestration

With task-returning operations I can describe the shape of a request in the same chain syntax.

```cpp
std::expected<Query, QueryError> prepare_query(const Request&);
ryx::task<std::expected<Rows, QueryError>> execute_query(const Query&);
std::expected<Report, ReportError> build_report(const Rows&);
ryx::task<void> publish_report(const Report&);

ryx::task<int> handle(Request request)
{
  co_return co_await ryx::run<"PrepareFailed">([&request] {
        return prepare_query(request);
      })
      .next<"QueryFailed">(execute_query)
      .next<"ReportFailed">(build_report)
      .ctx(RequestId{request.id})
      .match(
          [](const Report& report) -> ryx::task<int> {
            co_await publish_report(report);
            co_return 200;
          },
          ryx::on<"PrepareFailed">([](const auto&) { return 400; }),
          ryx::on<"QueryFailed">([](const auto&) { return 503; }),
          ryx::on<"ReportFailed">([](const auto&) { return 500; }));
}
```

The synchronous prepare stage runs first. If it succeeds, the executor awaits the query coroutine. The resumed query's result is checked before building a report. The asynchronous success handler receives the report by reference and can suspend while publishing it.

The first await can suspend on the application's actual I/O mechanism. The executor resumes as soon as that awaited operation completes. There is no polling loop in ryx.

Publishing here is terminal work. If it has an expected failure that should appear explicitly in the exhaustive contract, I add publication as a tagged stage returning a task of expected. If publication throws out of the success handler, that exception is an escaped coroutine exception and is rethrown by the task's consumer.

### Returning stable errors to another component

Exhaustive matches are useful even when an application's public API doesn't expose tags. A service can collapse several internal failures into stable public codes.

```cpp
enum class PublicError
{
  bad_request,
  unavailable,
  internal
};

using ResponseResult = std::expected<Response, PublicError>;

ResponseResult serve(Request request)
{
  return build_response(request).match(
      [](Response& response) -> ResponseResult {
        return std::move(response);
      },
      ryx::on<"ValidateFailed">([](const auto&) -> ResponseResult {
        return std::unexpected(PublicError::bad_request);
      }),
      ryx::on<"FetchFailed">([](const auto& failure) -> ResponseResult {
        report_failure(failure);
        return std::unexpected(PublicError::unavailable);
      }),
      ryx::on<"EncodeFailed">([](const auto& failure) -> ResponseResult {
        report_failure(failure);
        return std::unexpected(PublicError::internal);
      }));
}
```

The component owns the translation from private failures to its public contract. An additional internal tag forces that match to be reviewed, but its external type stays `ResponseResult`.

Alternatively, a function can return its chain as `auto`, exposing the complete failure set to its callers for further composition. A materialized chain's `Outcome` alias is useful for working with the generated representation directly.

## API reference

The public entry point is `<ryx/ryx.hpp>`. These tables collect the operations and their type requirements for reference.

### Chain operations

| Expression | Input | Output |
|---|---|---|
| `ryx::run<"Tag">(fn)` | Nullary fallible callable | Lazy chain |
| `ryx::run<"Tag", fn>()` | Compile-time nullary callable | Lazy chain |
| `std::move(plan).next<"Tag">(fn)` | Callable accepting prior `T&`, or nullary after void | Extended chain |
| `std::move(plan).next<"Tag", fn>()` | Compile-time callable | Extended chain |
| `std::move(plan).next(fn)` | Callable producing a child chain | Extended chain with merged tags |
| `std::move(plan).msg<"Text">()` | Latest stage must be tagged; non-empty message | Chain with changed failure type |
| `std::move(plan).ctx(value)` | Storable typed value | Chain with extended context |
| `std::move(plan).match(ok, arms...)` | Exactly one arm for each failure tag | Common handler output or task thereof |
| `ryx::Result outcome = std::move(plan)` | Synchronous chain | Generated owned result |
| `co_await std::move(plan)` | Asynchronous chain | Generated owned result |
| `ryx::task<Plan::Outcome> pending = std::move(plan)` | Asynchronous chain | Lazy task producing the outcome |

A chain also exposes `Payload`, `Outcome` and the compile-time `ASYNC` flag. These are useful for naming return types in generic code.

```cpp
auto plan = ryx::run<"ReadFailed">(read_settings)
    .next<"ParseFailed">(parse_port);

using Plan = decltype(plan);
using Outcome = Plan::Outcome;
static_assert(std::same_as<Plan::Payload, int>);
static_assert(!Plan::ASYNC);
```

### Result operations

| Expression | Contract |
|---|---|
| `ryx::ok(value)` | Creates a success marker for constructing a result. |
| `ryx::ok()` | Creates a void success marker. |
| `ryx::err(error)` | Creates `std::unexpected` of the decayed cause type. |
| `Result<T, E>(std::in_place, args...)` | Constructs a non-void success directly from its constructor arguments. |
| `Result<void, E>(std::in_place)` | Constructs a void success. |
| `Result<T, E>(std::unexpect, args...)` | Constructs a typed error directly from its constructor arguments. |
| `has_value()` / `operator bool()` | Tests the active branch. |
| `value()` | Checked success access; underlying native expected semantics. |
| `operator*()` / `operator->()` | Unchecked non-void success access. |
| `error()` | Accesses the error branch. |
| `value_or(value)` | Returns a non-void value or a fallback by value. |
| `error_or(error)` | Returns the error or a fallback by value. |
| `transform(fn)` | Maps the successful value, preserves E. |
| `transform_error(fn)` | Maps the error, preserves T. |
| `and_then(fn)` | Invokes a fallible callback on success, preserves error type. |
| `or_else(fn)` | Invokes a fallible callback on failure, preserves value type. |

`Result<T, E>::value_type` is T and `error_type` is E. The wrapper uses native expected for storage but is its own type. There is no public implicit conversion from an arbitrary native expected to a ryx result.

### Failure and task operations

```cpp
ryx::Failure<Tag, Error, Message, Context>
```

The last two template parameters have defaults, an empty static message and an empty tuple. A failure exposes `TAG`, `tag()`, `msg()`, `cause`, `ctx` and the `ContextType` alias.

```cpp
ryx::task<T>
```

The task is move-only. Its rvalue `operator co_await()` transfers frame ownership into the awaiter. It supports ordinary coroutine `co_return` (including void), suspension through compatible C++ awaitables, and continuation transfer. It does not expose a blocking `get()`, task spawning API or scheduler. Starting it means awaiting it in an appropriate coroutine.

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

The callable's concrete type remains available to the optimizer.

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

Adding `.ctx(value)` appends a field to the chain's context storage tuple. Its type becomes `Chain<Tail, JoinedContext<Frames, std::tuple<ContextStorage<T>>>>`. The eventual public tuple in each failure alternative is inferred from the active scopes and their materialized field types.

### Empty objects and object layout

Each `Stage` contains members equivalent to:

```cpp
[[no_unique_address]] Previous previous;
[[no_unique_address]] Operation operation;
```

The tagged operation contains its callable in another `[[no_unique_address]]` member. The chain tail, empty context tuple and match-arm callables follow the same idea.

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

A tag is a structural non-type template parameter:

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

A structural type of this form can be supplied as a template argument. Its literal bytes participate in type identity.

```cpp
using ReadFault = ryx::Failure<"ReadFailed", std::errc>;
using WriteFault = ryx::Failure<"WriteFailed", std::errc>;

static_assert(!std::same_as<ReadFault, WriteFault>);
```

The actual failure is defined in [failure.hpp](include/ryx/failure.hpp):

```cpp
template <FixedString Tag, class E, FixedString Message = "",
          class Context = std::tuple<>>
struct Failure
{
  static constexpr auto TAG = Tag;

  E cause;
  [[no_unique_address]] Context ctx;

  using ContextType = Context;
  template <class C> using WithContext = Failure<Tag, E, Message, C>;

  [[nodiscard]] static constexpr std::string_view tag() noexcept
  {
    return TAG.view();
  }

  [[nodiscard]] static constexpr std::string_view msg() noexcept
  {
    return Message.view();
  }
};
```

A failure has two non-static data members. The tag and message exist as compile-time values; their accessors return views into static character storage. Neither requires a string object inside each instance.

The `Context` template parameter defaults to an empty tuple. The compiler is free to overlap that empty subobject with other members through `[[no_unique_address]]`.

```cpp
using Plain = ryx::Failure<"ReadFailed", std::errc>;
using Described =
    ryx::Failure<"ReadFailed", std::errc, "Unable to read">;

static_assert(sizeof(Plain) == sizeof(Described));
static_assert(alignof(Plain) == alignof(Described));
static_assert(sizeof(Plain) == sizeof(std::errc));
static_assert(std::is_trivially_destructible_v<Plain>);
static_assert(std::same_as<Plain::ContextType, std::tuple<>>);
```

The last three properties are covered by the structured-context test for the supported build environment. Object layout remains subject to the compiler and ABI.

With context, the tuple is part of the failure's concrete layout:

```cpp
using RequestFailure = ryx::Failure<
    "ReadFailed", std::errc, "Unable to read",
    std::tuple<std::uint64_t, std::string>>;
```

This instance has space for the cause and both context fields. A materialized variant must provide enough storage for its largest possible failure alternative, even if the current outcome is success. A direct match operates on the specific failure type and can avoid this combined variant.

The generated failure carries its metadata as types and values that the compiler already understands. It can be inspected with a debugger, stored in standard containers where its construction requirements permit, and passed to ordinary function templates.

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

An arm's call operator accepts a `Failure` with that exact tag, along with its inferred cause, message and context tuple. The ordinary overload resolver selects the right handler.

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

That path avoids constructing and later inspecting the combined error variant. It still constructs the individual tagged failure on a failure path, including its empty or populated context tuple.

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

The actual template arguments are indexed from the computed boundaries. The synchronous suffix executes only if the fold completed successfully. When the success and failure handlers are synchronous and the retained suffix fits the existing 4 KiB storage budget, RYX executes the suffix through the synchronous executor instead of reserving its intermediate payloads in the coroutine frame. The planner descends into the final nested async chain, so a child's synchronous suffix can resume the parent suffix directly. Earlier borrowed values remain alive until the terminal finishes.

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

A `ChainFrame<Stage<Previous, Operation>, OnFailure, ContextRef, Terminal>` owns the frame for the previous part and the current operation. `locate<I>()` resolves the flattened index to the correct stage and supplies references to its callable, input and active context.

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

A tagged stage frame reserves storage only according to its payload, its terminal position and the handler selected for its failure tag.

```cpp
static constexpr std::size_t INLINE_RESULT_LIMIT = 256;
static constexpr bool RETAIN =
    (!std::is_void_v<typename Operation::Payload> &&
     (!Terminal || sizeof(Returned) > INLINE_RESULT_LIMIT)) ||
    AWAITS_FAILURE;
```

Intermediate non-void results are retained because a later operation can borrow from them. A void stage with a synchronous failure handler needs no retained result.

For the last stage, passing its successful value directly to a synchronous terminal can avoid a retained slot. If the returned expected/result is at most 256 bytes and its failure handler is synchronous, the executor can use a local result. The threshold includes the error alternative and result discriminator, rather than just the successful payload.

```text
small synchronous terminal:
  stage local result -> handler -> promise output

suspending terminal:
  result/failure retained in executor frame
      -> handler coroutine
      -> suspension
      -> completion
```

Larger terminal results remain in the frame to limit additional execution stack usage. Async success consumption retains the final value regardless of size. An async failure handler retains its typed failure so its argument is valid across suspension.

A child frame separately retains its child chain object. Its storage includes the embedded callables and contextual fields. A later operation can refer to data from those objects as long as the workflow is active.

The condition is evaluated during template instantiation. The resulting members are either `Held<Returned>` and `Held<Fault>` where necessary, or empty markers, using `[[no_unique_address]]`.

The [async storage benchmark](benchmarks/async_storage.cpp) exercises this optimization with 8-byte, 128-byte and 1,024-byte payloads, testing immediate completions and controlled suspend/resume. It measures requested allocation bytes separately from latency.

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

The context implementation is in [context.hpp](include/ryx/chain/context.hpp). The chain owns one typed tuple of stored fields. Each call to `.ctx(value)` extends its type, and the resulting context type becomes part of the chain's failure contract.

```cpp
template <class Tail, class Frames = std::tuple<>>
class Chain;
```

In the absence of context, Frames is `std::tuple<>`. A field like an integer becomes an integer in the tuple. A string literal can use the internal `InlineText<N>` storage type to defer the construction of an owning string until failure.

The public context type is calculated through `ContextValues<Frames>`. For example:

```text
stored fields:      tuple<InlineText<15>, RequestId, std::error_code>
materialized type: tuple<string, RequestId, std::error_code>
```

A child chain advertises the context types of its failures along with the corresponding tags and causes. The parent joins those failure context types with its own fields through `Tags::WithContext`. This determines the exact alternatives before any operation runs.

#### Active scopes

During execution, an active scope is represented by a typed reference to local storage and an embedded parent scope.

```cpp
template <class Local, class Parent>
struct Context
{
  using Values =
      JoinedContext<typename Parent::Values, ContextValues<Local>>;

  Local& local;
  [[no_unique_address]] Parent parent;

  // references() and take()
};
```

`NoContext` supplies an empty tuple of values and references. The context extension helper returns the existing parent unchanged if the local tuple is empty. A contextless intermediate child can therefore be skipped in the scope representation.

Consider a request with the following diagnostic fields:

```text
root:       RequestId{91}
  storage:  "reading invoice rows", DatabaseShard{2}
    query:  std::source_location::current()
```

The innermost failure's public context is:

```cpp
std::tuple<RequestId, std::string, DatabaseShard, std::source_location>
```

If the storage chain succeeds and a later root stage fails, the storage and query fields do not belong to that failure.

#### Materialization

When an operation returns an error, `Tagged::failure` moves its error into a typed failure and invokes `context.take()`.

```cpp
return {
    .cause = std::move(returned).error(),
    .ctx = context.take()
};
```

Each scope's `references()` returns a tuple of rvalue references to the owned fields, in parent-to-child order. The implementation combines those reference tuples and uses `std::apply` to construct the public context tuple.

```cpp
return std::apply(
    [](auto&&... values) {
      return Values(std::forward<decltype(values)>(values)...);
    },
    references());
```

Only references are concatenated during collection. Each owned field moves or converts into its final representation when the public tuple is constructed. A short inline array becomes a `std::string` at that point. A moved vector retains its own collection instead of having its elements copied into another vector by the context system.

Synchronous execution on a context-free chain carries no owned diagnostics. With context attached, storage construction and eventual failure materialization are distinct operations. The move-probe test in [structured_context.cpp](tests/chain/failure/structured_context.cpp) resets its move counter after construction, observes zero moves on the successful synchronous match, and observes one move into the failure tuple on the failing match.

The static type of the tuple grows with the field count. Very large sets of runtime breadcrumbs can be represented as a single vector or custom diagnostic object to keep compilation and type size manageable.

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
| [failure/context.cpp](tests/chain/failure/context.cpp) | Owned context, empty text, inline character-array snapshots, large vector fields, parent-to-child ordering and exclusion of successful child context. |
| [failure/structured_context.cpp](tests/chain/failure/structured_context.cpp) | Heterogeneous tuples, move-only fields, references, source locations, fifteen nested levels, context-free failure layout and suspended handlers. |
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

The context stress test attaches 4,096 numbered breadcrumbs as a single vector field, followed by a separate text field. It verifies their order and ownership across a failure. Other tests mutate the original text buffers after constructing the chain to verify that the captured context contains the original text. The structured-context test checks a fifteen-level typed tuple and verifies that a synchronous success performs no failure-context materialization moves.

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
| Wrong context-bearing failure type | `ryx error handler must accept its tagged failure type` |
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

The library was designed for workflows where I want typed errors and exhaustive routing without paying for a runtime pipeline engine.

On the accepted-order trading path, direct matching takes **25.04 ns per event**, or **39.94 million events per second** on one thread. A handwritten implementation of the same tagged failure contract takes 24.76 ns. The difference is 0.28 ns.

The manual implementation that just propagates a domain error takes 21.68 ns. Compared with that implementation, direct matching adds 3.36 ns per event.

Both synchronous benchmark families record zero heap allocations. The asynchronous payment workload makes the same number of allocations as manual coroutine composition. The requested coroutine frame sizes differ, and I measure those as well.

The trading and payment figures are from my reference run documented in [benchmarks/README.md](benchmarks/README.md), using an Intel Core i7-1255U, GCC 16.1.0, C++23, `-O3 -DNDEBUG -fno-exceptions -fno-rtti`, without LTO. Batch timing used five samples of 500,000 operations each. The current harness also measures mixed feeds, paired deltas, typed context and terminal storage; the supplied reference timing run predates those additions.

### What is actually being measured?

I benchmark complete workflows, from construction through execution and consumption. The fast measurements use context-free chains without optional messages and compare five implementations of the same domain operations.

| Implementation | Error representation and execution |
|---|---|
| Manual | Native expected, explicit branch checks and early returns. |
| Native monadic | Standard expected monadic operations, with explicit awaits on async paths. |
| Manual tagged | Explicit branch checks with the equivalent generated-style tagged failure variant. |
| ryx match | Execute the chain and immediately dispatch each failure to its own typed arm. |
| ryx result | Execute the chain, materialize the combined result and inspect its active branch. |

Manual is the leanest representation in these workloads: it returns the common domain error directly. Manual tagged is the appropriate reference for the cost of generating and consuming the equivalent richer failure representation. Both comparisons are useful.

The domain operations are compiled separately from the workflow implementations. There is no link-time optimization. Each implementation consumes the same prepared inputs and returns the same business outcome. Checksums and state verification make sure the measured code does useful work.

The unit is ns/event or ns/order for the entire workflow. Dividing a result by its stage count does not produce a valid isolated cost per `.next()`: different operations have different branches and the optimizer treats the composed function as a whole.

### Trading

The [trading benchmark](benchmarks/trading/) models the processing of one instrument's binary quotes in memory. Each packet contains six 32-bit fields, encoded into 24 bytes.

```cpp
struct Quote
{
  std::uint32_t sequence;
  std::uint32_t symbol;
  std::uint32_t bid;
  std::uint32_t ask;
  std::uint32_t bid_size;
  std::uint32_t ask_size;
};
```

Decoding checks and reads the packet. Validation rejects invalid quotes or instruments. The update operation modifies the in-memory order book, rejecting stale sequence numbers. A decision operation produces an optional buy order and enforces quantity and notional limits.

```cpp
auto runner(Request request)
{
  return ryx::run<"DecodeFailed">([request] {
        return decode(request.packet);
      })
      .next<"ValidateFailed">([&limits = request.limits](Quote quote) {
        return validate(quote, limits);
      })
      .next<"UpdateFailed">([&book = request.book](Quote quote) {
        return update(book, quote);
      })
      .next<"RiskRejected">([&limits = request.limits](const Quote& quote) {
        return decide(quote, limits);
      });
}
```

The direct-match implementation maps each tagged failure back to the shared domain error for comparison with the other implementations:

```cpp
Outcome match(Request request)
{
  const auto failure = [](const auto& fault) -> Outcome {
    return std::unexpected(fault.cause);
  };

  return runner(request).match(
      [](const Decision& decision) -> Outcome { return decision; },
      ryx::on<"DecodeFailed">(failure),
      ryx::on<"ValidateFailed">(failure),
      ryx::on<"UpdateFailed">(failure),
      ryx::on<"RiskRejected">(failure));
}
```

An empty optional is a successful no-order decision. The workflow does not treat the absence of a trading signal as a failure.

| Scenario | Execution |
|---|---|
| Order accepted | All four operations succeed and produce an order. |
| No signal | Valid quote and book update, followed by a successful empty decision. |
| Malformed packet | A 23-byte input fails at decoding. |
| Risk rejected | Book update succeeds, then the decision fails its risk check. |
| Mixed feed | Pseudorandom mix of approximately 70% accepted, 20% no signal, 9% risk rejected and 1% invalid instrument; included in the revised harness. |

**Nanoseconds per event**, reference measurements:

| Scenario | Manual | Native monadic | Manual tagged | ryx match | ryx result |
|---|---:|---:|---:|---:|---:|
| Order accepted | 21.68 | 21.99 | 24.76 | 25.04 | 27.10 |
| No signal | 21.93 | 21.46 | 22.56 | 23.12 | 23.16 |
| Malformed packet | 5.88 | 5.89 | 7.28 | 7.17 | 7.30 |
| Risk rejected | 18.63 | 18.69 | 19.92 | 20.71 | 20.11 |

**Incremental time over manual checks**, calculated from the displayed reference values:

| Scenario | Match (ns) | Result (ns) | Match over manual tagged (ns) |
|---|---:|---:|---:|
| Order accepted | +3.36 | +5.42 | +0.28 |
| No signal | +1.19 | +1.23 | +0.56 |
| Malformed packet | +1.29 | +1.42 | -0.11 |
| Risk rejected | +2.08 | +1.48 | +0.79 |

All five implementations recorded zero heap allocation calls and zero requested allocation bytes in the four measured scenarios.

The reference run does not contain timings for the new mixed feed. Its purpose is to measure execution when the branch outcomes vary within one batch instead of repeating one fixed outcome for the entire sample.

### Payments

The [payment benchmark](benchmarks/payments/) parses an order, validates its quantities, calculates pricing and performs an authorization decision. Amounts are represented in integer cents.

The preparation steps are regular functions. The authorization step has synchronous and asynchronous versions.

```cpp
auto prepare(Request request)
{
  return ryx::run<"ParseFailed">([request] {
        return parse(request);
      })
      .next<"ValidationFailed">(validate)
      .next<"PricingFailed">(price);
}

auto authorize_sync(Request request)
{
  return prepare(request)
      .next<"AuthorizationFailed">(authorize);
}

auto authorize_coroutine(Request request)
{
  return prepare(request)
      .next<"AuthorizationFailed">(authorize_async);
}
```

The first three stages compose into the async executor's synchronous prefix. The actual authorization task is created only after they succeed.

**Nanoseconds per order**, reference measurements:

| Scenario | Manual | Native monadic | Manual tagged | ryx match | ryx result |
|---|---:|---:|---:|---:|---:|
| Sync success | 27.36 | 32.72 | 27.19 | 30.50 | 31.58 |
| Sync parse failure | 8.52 | 13.60 | 12.63 | 14.68 | 14.18 |
| Sync credit rejected | 27.67 | 32.77 | 27.48 | 31.09 | 30.89 |
| Async success | 56.55 | 60.25 | 57.57 | 62.93 | 58.04 |
| Async parse failure | 33.44 | 38.76 | 33.87 | 33.32 | 35.74 |
| Async credit rejected | 56.19 | 60.82 | 58.00 | 61.60 | 59.66 |

The synchronous family makes zero heap allocations on all measured paths.

The fast async authorization coroutine completes without external suspension. Its benchmark isolates coroutine and workflow overhead from network or timer latency. Real suspension behavior is exercised separately in the async storage benchmark and in the lifetime tests.

### Absolute and relative overhead

Relative overhead makes sense alongside the absolute time. In the trading benchmark, a malformed packet costs the manual implementation only 5.88 ns. Another 1.29 ns is therefore 21.94% over that particular baseline.

The following percentages are computed from the rounded reference timings.

| Trading scenario | Match vs manual | Result vs manual |
|---|---:|---:|
| Order accepted | +15.50% | +25.00% |
| No signal | +5.43% | +5.61% |
| Malformed packet | +21.94% | +24.15% |
| Risk rejected | +11.16% | +7.94% |

| Payment scenario | Match vs manual | Result vs manual |
|---|---:|---:|
| Sync success | +11.48% | +15.42% |
| Sync parse failure | +72.30% | +66.43% |
| Sync credit rejected | +12.36% | +11.64% |
| Async success | +11.28% | +2.63% |
| Async parse failure | -0.36% | +6.88% |
| Async credit rejected | +9.63% | +6.18% |

In the fastest paths, there is very little domain computation against which to amortize a failure abstraction. The synchronous payment parse failure traverses just the first stage, adding 6.16 ns on the match path and 5.66 ns on the result path.

I include the short paths precisely because these are the cases where overhead is easiest to see. The percentages describe these benchmark operations and should be evaluated in the context of the actual workload.

### Translating the numbers into CPU budget

In the accepted trading path, one thread executes about 39.94 million complete workflows per second with direct matching, versus 46.13 million with manual checks.

Assuming the 3.36 ns incremental cost remained representative over a larger batch, the additional serial CPU time would be:

| Events | Additional CPU time |
|---:|---:|
| 1,000 | 3.36 µs |
| 100,000 | 0.336 ms |
| 1,000,000 | 3.36 ms |
| 10,000,000 | 33.6 ms |
| 40,000,000 | 134.4 ms |

For a path saturating a core with very little other work, that is a meaningful cost. The equivalent arithmetic for the 0.28 ns difference against handwritten tagged propagation is 0.28 ms per million events.

Using 7 ns as a rough scale reference:

| Total operation latency | 7 ns as a proportion |
|---|---:|
| 100 ns | 7% |
| 1 µs | 0.7% |
| 100 µs | 0.007% |
| 1 ms | 0.0007% |
| 10 ms | 0.00007% |
| 100 ms | 0.000007% |
| 500 ms | 0.0000014% |

These are arithmetic examples. They do not imply a fixed 7 ns cost for arbitrary workloads.

### Batch latency versus individual latency

The primary timing measurement amortizes two clock reads over a large batch of events. Its output is a median of batch averages.

The separate individual-event timing mode measures each operation. The reference accepted-order p99 figures were:

| Implementation | p99 measured event latency (ns) |
|---|---:|
| Manual | 30 |
| Native monadic | 41 |
| Manual tagged | 55 |
| ryx match | 46 |
| ryx result | 42 |

Those measurements include clock reads and scheduling variability. The revised harness includes a clock-only reference and reports p50, p99, p99.9 and the observed maximum when invoked with `--tails`.

Percentiles are computed from distributions; subtracting the two reported p99 values does not isolate library overhead. For actual latency requirements I measure the workflow under the expected hardware, input distribution, compiler configuration and load.

### Why direct match can cost less than a materialized result

Direct matching can branch to the selected typed handler as soon as a stage fails. The executor creates that failure object and invokes the callback without first constructing the combined variant.

Materialization produces the complete success/error representation. The consumer then examines its active branch and, if appropriate, visits the error variant.

For accepted orders the reference timings are 25.04 ns for match and 27.10 ns for materialization. On risk rejection, the result path takes 20.11 ns and match takes 20.71 ns. The compiler can generate different code for the two complete implementations.

My preference is direct matching when I know what to do with all the failures at that boundary. I use the result terminal when the typed outcome needs to be retained, transferred or transformed further.

### Coroutine allocations

In the fast async payment workload the measured coroutine allocations are:

| Scenario | Manual | Native monadic | Manual tagged | ryx match | ryx result |
|---|---:|---:|---:|---:|---:|
| Success | 3 / 264 B | 3 / 264 B | 3 / 280 B | 3 / 352 B | 3 / 416 B |
| Parse failure | 2 / 208 B | 2 / 208 B | 2 / 224 B | 2 / 296 B | 2 / 360 B |
| Credit rejected | 3 / 264 B | 3 / 264 B | 3 / 280 B | 3 / 352 B | 3 / 416 B |

The columns report allocation calls and **cumulative requested bytes per order**. The allocations on the success path are the driver, workflow and authorization coroutine frames. Early parse failure skips the authorization frame.

Direct matching requests 88 more bytes per order than manual checks, and materialization requests 152 more bytes. The latter requests 64 more bytes than direct matching on the corresponding paths.

There is no allocation per synchronous stage, and composing a nested chain does not automatically introduce another executor coroutine. A task-returning operation still needs valid coroutine storage. The compiler may elide coroutine allocations under suitable conditions.

The byte counts include all measured allocations, rather than peak resident memory or the usable size after allocator rounding. A service holding thousands of concurrently suspended workflows needs to measure retained memory under its real suspension patterns.

### Simulated service latency

The delayed-payment experiment replaces external authorization latency with a blocking `std::this_thread::sleep_for()` inside the authorization task. It measures the complete request on the calling thread. There is no HTTP traffic or remote service.

Median of three requests per implementation and configured delay, in milliseconds:

| Configured wait (ms) | Manual | ryx match | ryx result |
|---:|---:|---:|---:|
| 0 | 0.000156 | 0.000168 | 0.000178 |
| 10 | 10.067715 | 10.127888 | 10.121403 |
| 100 | 100.122428 | 100.126588 | 100.148232 |
| 300 | 300.119370 | 300.124048 | 300.115172 |
| 500 | 500.127358 | 500.205762 | 500.127980 |
| 1,000 | 1000.274082 | 1000.196167 | 1000.208853 |

The no-delay measurements are 156 ns, 168 ns and 178 ns. The delayed measurements include sleep precision and operating-system wake-up variability.

For the 500 ms workload, all implementations finish in approximately 500 ms. The test illustrates the size of local workflow overhead against service-scale waiting time. It does not measure a real asynchronous I/O implementation.

### Context benchmark

The [context benchmark](benchmarks/context.cpp) isolates context construction, failure propagation and rendering-independent consumption. It exercises empty context, short strings, a longer literal, nested scopes and mixed typed metadata. Success and failure are measured separately.

Allocation counting uses a separate executable from the timing run. The program verifies the expected fields and a checksum so that it cannot simply discard the diagnostic result.

The current implementation is designed to keep the context-free case compact and avoid allocating a string solely to capture a short character array on successful paths. A long dynamic string, an explicitly attached vector or a custom object may allocate according to its own implementation.

The supplied reference timing tables do not include this track. I leave its numbers to a run of the actual benchmark; no estimate is substituted for a measurement.

### Async terminal storage

The [async storage benchmark](benchmarks/async_storage.cpp) makes an asynchronous operation produce payloads of 8, 128 and 1,024 bytes. Each case runs with immediate completion and with controlled suspension through the same ManualEvent mechanism used in the tests.

A synchronous terminal can consume a small final result locally. If the result object exceeds 256 bytes or if its handler may suspend, retention rules keep the storage in the execution frame as required.

The benchmark measures both runtime and requested allocation bytes. Including actual suspension is important here: a synchronous-completion coroutine might be optimized differently from a coroutine that must preserve live objects across an external event.

The source includes the storage benchmark but no reference measurements for this track. It can be run independently on the deployment compiler.

### What contributes to the remaining overhead?

The implementation removes several sources of work at the structural level.

| Mechanism | Runtime consequence |
|---|---|
| Embedded typed stages | No separately allocated operation graph. |
| Concrete callable types | No mandatory std::function or dynamic dispatch per stage. |
| Structural string template parameters | No runtime search for a matching tag. |
| Compile-time tag set | Coverage is established before execution. |
| Shared failure routing | Child chains need no intermediary generated outcome. |
| Flattened asynchronous boundaries | Synchronous segments and nested chains avoid separate executor tasks. |
| Direct terminal output construction | The async executor avoids an intermediate output move into the promise on synchronous terminal paths. |
| Typed context storage | No mandatory context string vector on a context-free workflow. |

Execution still invokes the stages, checks their result discriminators and gives live objects the lifetime their consumers require. A materialized outcome has to be constructed, with its variant alternative on failure.

The compiler sees all stage and handler types. Depending on the surrounding code, it can inline calls, scalar-replace intermediate objects or eliminate whole objects that never need an address. A measurement of the complete workflow is more useful to me than counting C++ source statements.

### Inspecting optimized machine code

A small x86-64 GCC 14.2 experiment, built against the supplied headers, demonstrates what happens once the executor is fully inlined. These functions use two fallible operations with unsigned values.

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

Under `-O3 -DNDEBUG -fno-exceptions -fno-rtti` the two functions emitted identical instructions, excluding addresses and alignment padding:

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

No chain object, error variant, heap allocation or runtime tag dispatch survives in this emitted function. The tags have done their work in the compiler.

The trading and payment benchmarks deliberately compile domain operations and workflows separately, which presents different inlining opportunities. The assembly experiment proves that this particular abstraction can disappear completely; the reference benchmark quantifies the whole separately compiled workflow.

### Object layout experiment

GCC 14.2, x86-64, libstdc++, using the supplied headers:

| Object | sizeof |
|---|---:|
| Five-stage context-free chain of distinct stateless lambdas | 1 B |
| Single-stage chain capturing an unsigned integer | 4 B |
| Two-stage chain with a function pointer and one stateless lambda | 8 B |
| Stateless chain with inline `"starting client"` | 16 B |
| Stateless chain with an owned `std::string("starting client")` | 32 B |
| `ryx::Failure<"A", bool>` | 1 B |
| Same failure with a compile-time message | 1 B |
| Bool-cause failure with one owned string context field | 40 B |
| `ryx::task<int>` | 8 B |
| `ryx::task<int>::promise_type` | 24 B |
| Five-alternative variant of context-free bool-cause failures | 2 B |
| `ryx::Result<unsigned, ...>` using that failure variant | 8 B |

The 1-byte plan is the minimum size of a complete object on this ABI. It does not describe the stack consumption of its operations. The 24-byte promise is only one part of a complete coroutine frame.

The checks for message-size equality and context-free scalar failure layout also exist in the test suite. I measure concrete types on the target compiler rather than relying on a fixed layout for all C++ implementations.

### Reproducing the measurements

The [benchmark documentation](benchmarks/README.md) contains the complete methodology and commands. The harness covers trading and payments, allocation instrumentation, context and coroutine storage. Its audit mode uses compiler stack estimates, symbol sizes, disassembly and paired timing measurements.

The timing run rotates the implementation order between batches. Allocation measurements run in separate instrumented processes. Paired deltas compare corresponding rounds and therefore need not equal the difference of the two rounded medians.

See [run.py](benchmarks/run.py) and [audit.py](benchmarks/audit.py) for the actual compiler flags and tracks.

## License

[Apache License 2.0](LICENSE).
