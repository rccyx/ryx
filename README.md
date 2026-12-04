# ryx

A header-only error-handling library for C++23 built on `std::expected`. If you know Rust, `next` is propagation `?`, `ctx` works like `anyhow` context, and `match` gives you **exhaustive** matching that can return **any type** without exceptions, RTTI, or manual boilerplate enums/classes.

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

When you plug those functions into a workflow, `ryx` chains steps with different error types into one lazy pipeline with distinct error types.

The first failure short-circuits everything after it and arrives tagged (i.e: `<"NetworkFailedDatabaseRead">`) with the exact step that produced it. 

It builds the combined error union automatically at compile time and forces you to **handle every single failure** tag when you consume the chain.

Tags are unique ad-hoc error types created on demand, so you **never have to write boilerplate enums/classes or throw exceptions.** Each tag is unique, so each error is unique, regardless of nesting.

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

**Matching** is checked at **compile time:** a missing arm, misspelled tag, or duplicates fails the build. Sync functions and coroutines compose in the same chain seamlessly, meaning **sync upgrades on async auto if any link in the chain is async.**

Extremely, and I mean extremely bare metal perf (single digit nanoseconds).

Almost no overhead: a full trading workflow (decode a binary quote, validate it, update the order book, and run a risk check) executes in `24.04 ns` per event (`41.59 million` events per second on a single thread), adding just **`1.81 ns` of overhead over hand-written `std::expected`.**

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

<pre>
<a href="#overview">Overview</a>
├── <a href="#summary">Summary</a>
│   ├── <a href="#the-core-problem-ryx-solves">The core problem ryx solves</a>
│   └── <a href="#building-lazy-chains-run-and-next">Building lazy chains (run and next)</a>
├── <a href="#what-you-get">What you get</a>
│   ├── <a href="#short-circuiting">Short-circuiting</a>
│   ├── <a href="#same-error-type-different-tags">Same error type, different tags</a>
│   ├── <a href="#exhaustive-handling-checked-by-the-compiler">Exhaustive handling, checked by the compiler</a>
│   ├── <a href="#messages-and-context">Messages and context</a>
│   ├── <a href="#propagation-through-nested-chains">Propagation through nested chains</a>
│   └── <a href="#sync-and-async-in-one-chain">Sync and async in one chain</a>
├── <a href="#install">Install</a>
├── <a href="#why-i-made-this">Why I made this</a>
│   ├── <a href="#the-problem-with-exceptions">The problem with exceptions</a>
│   ├── <a href="#existing-solutions">Existing solutions</a>
│   ├── <a href="#where-stdexpected-stops">Where std::expected stops</a>
│   └── <a href="#what-ryx-does">What ryx does</a>
├── <a href="#api-at-a-glance">API at a glance</a>
├── <a href="#rust-equivalents">Rust equivalents</a>
├── <a href="#guide">Guide</a>
│   ├── <a href="#build-a-chain">Build a chain</a>
│   ├── <a href="#tags">Tags</a>
│   ├── <a href="#messages">Messages</a>
│   ├── <a href="#context">Context</a>
│   ├── <a href="#what-a-failure-carries">What a failure carries</a>
│   ├── <a href="#write-a-stage">Write a stage</a>
│   ├── <a href="#run-a-chain">Run a chain</a>
│   ├── <a href="#match">Match</a>
│   ├── <a href="#render-failures">Render failures</a>
│   ├── <a href="#short-circuit-semantics">Short-circuit semantics</a>
│   ├── <a href="#put-one-chain-inside-another">Put one chain inside another</a>
│   ├── <a href="#error-propagation">Error propagation</a>
│   ├── <a href="#mixing-sync-and-async">Mixing sync and async</a>
│   ├── <a href="#async-match-handlers">Async match handlers</a>
│   ├── <a href="#inspect-the-outcome-directly">Inspect the outcome directly</a>
│   └── <a href="#wrapping-throwing-code">Wrapping throwing code</a>
├── <a href="#compile-time-guarantees">Compile-time guarantees</a>
├── <a href="#how-it-works">How it works</a>
│   ├── <a href="#a-chain-is-a-type">A chain is a type</a>
│   ├── <a href="#tags-and-exhaustive-match">Tags and exhaustive match</a>
│   ├── <a href="#sync-chains">Sync chains</a>
│   ├── <a href="#async-chains">Async chains</a>
│   └── <a href="#lazy-context-breadcrumbs">Lazy context breadcrumbs</a>
├── <a href="#performance">Performance</a>
│   ├── <a href="#trading">Trading</a>
│   ├── <a href="#payments">Payments</a>
│   ├── <a href="#delayed-payments">Delayed payments</a>
│   ├── <a href="#reading-the-numbers">Reading the numbers</a>
│   └── <a href="#why-its-this-fast">Why it's this fast</a>
├── <a href="#lifetimes-and-ownership">Lifetimes and ownership</a>
├── <a href="#limits">Limits</a>
└── <a href="#license">License</a>
</pre>

## Summary

Ryx is a header-only C++23 error-handling library built on top of `std::expected`. It brings Rust-style ergonomic error propagation (`?`), diagnostic breadcrumbs (`anyhow::Context`), and compiler-enforced exhaustive pattern matching (`match`) into C++ without exceptions, RTTI or hand-written error enums. Tags and messages cost no runtime storage, and sync chains allocate no executor frames.

### The core problem ryx solves

C++23 introduced `std::expected<T, E>`, which solves the hidden control-flow issues of exceptions by putting errors in function signatures. However, chaining multiple `std::expected` functions together in real workflows exposes two major pain points:

- **Error type mismatches:** `std::expected::and_then` requires every step in a pipeline to return the exact same error type `E`. If step 1 returns `IoError`, step 2 returns `JsonError`, and step 3 returns `NetError`, you have to manually define a wrapper struct or `std::variant`, write an enum to track which step failed, and manually check, convert and return early after every single call.
- **Loss of context:** If two steps both return `std::errc::invalid_argument`, a raw error code doesn't tell you which step failed or what high-level task the application was performing.

Ryx eliminates the wrapper types and early-return boilerplate by letting you chain heterogeneous `std::expected` functions directly while automatically generating a tagged failure union at compile time.

### Building lazy chains (run and next)

A ryx pipeline is a lazy value. Nothing executes when you construct it. Execution only begins when you consume the chain via `.match()`, convert it to a `ryx::Result`, or `co_await` it.

```cpp
auto client_chain(std::string_view path) {
  return ryx::run<"ReadFailed">([path] { return read_file(path); })
      .next<"ParseFailed">(parse_port)      // receives read_file's output; skipped on failure
      .next<"ConnectFailed">(connect_port)  // receives parse_port's output; skipped on failure
      .ctx("starting client");
}
```

- **Short-circuiting:** The first step that returns an unexpected error immediately stops execution and skips all subsequent steps.
- **Nested composition:** Calling `.next(other_chain_fn)` without a tag embeds a sub-chain directly into the parent chain. The child's tags merge into the parent's failure set automatically.
- **Immediate dispatch (`.match()`):** You pass a success handler and one `ryx::on<"Tag">` handler for every tag in the chain (including nested chains). Missing a tag, misspelling a tag, adding a handler for a non-existent tag, duplicating a tag, or returning mismatched types across handlers all trigger compile-time errors.

## What you get

### Short-circuiting

The first failed operation stops the chain. Everything after it is skipped.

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

Only the handler for `ParseFailed` runs. Later callbacks are never invoked and later async operations are never started.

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

### Same error type, different tags

Two operations can return the same error type. The tag tells you which one failed.

```cpp
ryx::run<"ReadFailed">(read)
    .next<"WriteFailed">(write);
```

Both can return `std::expected<T, std::errc>`. The compiler still distinguishes `ReadFailed` from `WriteFailed`.

Tags are compile-time strings declared at the call site, and they need no enum, registry or prior declaration.

### Exhaustive handling, checked by the compiler

```cpp
// compiles
.match(
    [](Socket&) { return 0; },
    ryx::on<"ReadFailed">(on_read),
    ryx::on<"ParseFailed">(on_parse),
    ryx::on<"ConnectFailed">(on_connect))

// does not compile: ParseFailed is unhandled
.match(
    [](Socket&) { return 0; },
    ryx::on<"ReadFailed">(on_read),
    ryx::on<"ConnectFailed">(on_connect))

// does not compile: "ReadFled" is not a tag in this chain
.match(
    [](Socket&) { return 0; },
    ryx::on<"ReadFled">(on_read),
    ryx::on<"ParseFailed">(on_parse),
    ryx::on<"ConnectFailed">(on_connect))
```

When a step is added to a chain later, every match over it stops compiling until it handles the new tag. Handlers can appear in any order and return any type, as long as they all return the same one.

### Messages and context

A tag names the operation. A message describes its failure. Context describes the larger job.

```cpp
auto load_config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .next<"ParseFailed">(parse)
        .msg<"Invalid configuration format">()
        .ctx("Loading configuration");
}
```

Rendered by a handler (see [render failures](#render-failures)):

```text
Unable to read configuration [ReadFailed]
  context: Loading configuration
  cause: Permission denied
```

Messages are compile-time strings with no per-instance storage. Context strings can be runtime values, and they're only assembled into a vector when a step actually fails.

### Propagation through nested chains

A chain can contain other chains. Failures travel up with their tag, message and cause intact, and context stacks from the outside in.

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

A failure from `read()` propagates through all three chains:

```text
Unable to read configuration [ReadFailed]
  context: Starting server
  context: Initializing application
  context: Reading settings
  cause: Permission denied
```

One match handles every tag from every nested chain. A child chain needs no tag of its own because its operations already declare theirs.

### Sync and async in one chain

```cpp
auto fetch_user() {
    return ryx::run<"TokenFailed">(read_token)
        .next<"FetchFailed">(fetch_user_async)
        .msg<"Unable to fetch user">()
        .next<"ParseFailed">(parse_user)
        .ctx("Loading user");
}

auto outcome = co_await fetch_user();
```

`read_token` and `parse_user` are synchronous. `fetch_user_async` returns a `ryx::task`. Ryx detects that and promotes the whole chain, so you `co_await` the chain and never the individual stages. Execution stays sequential.

When the fetch fails, parsing never runs:

```text
Unable to fetch user [FetchFailed]
  context: Loading user
  cause: Connection timed out
```

## Install

Header-only. Include `<ryx/ryx.hpp>` and compile with a C++23 compiler and standard library.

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

## Why I made this

I have issues with exceptions. Then I have issues with `std::expected`, which is supposed to fix exceptions.

### The problem with exceptions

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

### What ryx does

`ryx` makes working with `std::expected` way easier. Way better DX.

The opening example keeps the three application functions untouched. Ryx builds the combined failure type from the tags and checks the match arms against that same set of tags. The chain short-circuits like Rust's `?`, and `.ctx()` records what the application was doing when it failed, the same idea as `anyhow`'s `context`.

Am I brainrotted with Rust? No, this is a problem that needs fixing.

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

## Rust equivalents

| Rust | ryx |
|---|---|
| `?` | `.next<"Tag">(fn)`, stops at the first failure |
| `.map_err(StartupError::Parse)` | the tag `<"ParseFailed">`, original cause kept in `failure.cause` |
| `enum StartupError { ... }` | generated from the tags, nothing to declare |
| `.context("...")` (anyhow) | `.ctx("...")` |
| exhaustive `match` on the error | `.match(ok, ryx::on<"Tag">(...), ...)` |
| calling a function that also uses `?` | `.next(child_chain)` |
| `async fn` and `.await` | `ryx::task` and `co_await`, the chain promotes itself |
| `Result<T, E>` | `std::expected<T, E>` or `ryx::Result<T, E>` |
| `Ok(v)` and `Err(e)` | `ryx::ok(v)` and `ryx::err(e)` |

A Rust `?` runs where it sits. A ryx chain is a value, and nothing runs until you match it, convert it to a `ryx::Result`, or `co_await` it.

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

Tags are compile-time strings encoded into the failure type. Nothing is compared, hashed, looked up or registered at runtime.

A tag matters most when two functions share an error type. If both return `std::errc::invalid_argument`, the code is identical but the right response can differ, and the tag says which operation returned it.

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

The same data can become an HTTP response, an exit code or a structured log.

### Short-circuit semantics

The first failed operation stops execution. Later callbacks are never invoked and later async operations are never started. The flow is in [what you get](#short-circuiting).

Operations completed before the failure aren't rolled back. RAII handles destruction and cleanup.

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

A failure keeps its original tag, message and cause as it travels up through nested chains. Parent context precedes child context. The outermost chain handles the failure once. Propagation and composition behave the same in sync and async chains. The three-layer example is in [what you get](#propagation-through-nested-chains).

> [!NOTE]
> An exception escaping an operation isn't converted into a tagged failure. It propagates through normal C++ exception mechanisms. See [wrapping throwing code](#wrapping-throwing-code).

### Mixing sync and async

A coroutine stage returns `ryx::task<ryx::Result<T, E>>` or `ryx::task<std::expected<T, E>>`.

An async stage or async child promotes the entire chain. Awaiting the chain or its match task starts the work, including the synchronous prefix. Execution stays sequential.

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

If fetching fails, parsing and saving never execute, and the failure renders with the full context stack:

```text
Unable to fetch user [FetchFailed]
  context: Starting application
  context: Loading user
  cause: Connection timed out
```

Ryx runs the composed async pipeline in one executor coroutine, alongside your own coroutines. It has no internal scheduler, worker pool or automatic parallelism.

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

Measured on an Intel Core i7-1255U with GCC 16.1.0, C++23, `-O3 -DNDEBUG -fno-exceptions -fno-rtti`.

Three implementations run the same operations on the same inputs and return the same outcome:

| Implementation | Error handling |
|---|---|
| Manual | Checks each `std::expected` and returns failures explicitly |
| Ryx match | Composes the operations and handles success and tagged failures with `.match()` |
| Ryx result | Composes the same operations, materializes a `ryx::Result` and inspects it |

Every measurement includes building the chain, running it, handling the outcome and destroying it. Failure tags take no per-instance storage, and these runs attach no messages or context.

### Trading

Decode a 24-byte binary quote, validate it, update the order book, and make a risk-checked buy decision. Single thread, in memory.

Time per market event:

| Scenario | Manual | Ryx match | Ryx result |
|---|---:|---:|---:|
| Order accepted | 22.23 ns | 24.04 ns (+1.81) | 24.52 ns (+2.29) |
| No signal | 19.16 ns | 19.24 ns (+0.08) | 19.61 ns (+0.45) |
| Malformed packet | 6.08 ns | 7.21 ns (+1.13) | 7.74 ns (+1.66) |
| Risk rejected | 28.09 ns | 26.74 ns (-1.35) | 33.96 ns (+5.87) |

Throughput in millions of events per second:

| Scenario | Manual | Ryx match | Ryx result |
|---|---:|---:|---:|
| Order accepted | 44.98 | 41.59 | 40.79 |
| No signal | 52.20 | 51.98 | 51.00 |
| Malformed packet | 164.42 | 138.65 | 129.22 |
| Risk rejected | 35.60 | 37.40 | 29.45 |

For an accepted order, ryx match records a p99 of 33 ns against 30 ns for manual, and a p99.9 of 123 ns against 110 ns.

Every trading implementation records zero heap allocations in every scenario.

### Payments

Parse an order, validate it, price it with a bulk discount, and authorize payment, with money in integer cents.

Synchronous, time per order:

| Scenario | Manual | Ryx match | Ryx result |
|---|---:|---:|---:|
| Success | 26.80 ns | 33.40 ns (+6.61) | 34.50 ns (+7.70) |
| Parse failure | 8.22 ns | 17.35 ns (+9.13) | 17.91 ns (+9.69) |
| Credit rejected | 26.58 ns | 35.43 ns (+8.85) | 35.39 ns (+8.80) |

Every synchronous payment scenario records zero heap allocations.

Asynchronous (coroutine authorization), time per order:

| Scenario | Manual | Ryx match | Ryx result |
|---|---:|---:|---:|
| Success | 54.42 ns | 57.07 ns (+2.65) | 57.80 ns (+3.38) |
| Parse failure | 33.76 ns | 34.70 ns (+0.94) | 39.49 ns (+5.73) |
| Credit rejected | 51.45 ns | 60.26 ns (+8.82) | 64.85 ns (+13.41) |

Heap allocations per async order, as calls / total requested bytes:

| Scenario | Manual | Ryx match | Ryx result |
|---|---:|---:|---:|
| Success | 3 / 280 B | 3 / 456 B | 3 / 640 B |
| Parse failure | 2 / 216 B | 2 / 392 B | 2 / 576 B |
| Credit rejected | 3 / 280 B | 3 / 456 B | 3 / 640 B |

All implementations make the same number of allocation calls. Those calls cover the coroutine driver, the workflow coroutine and the authorization coroutine. Ryx match requests 176 additional bytes per order and the materialized result requests 360.

### Delayed payments

The same $95 payment with a simulated authorization wait. The sleep blocks the calling thread and stands in for a payment service's response time. Median of three complete requests per delay, in milliseconds:

| Configured wait | Manual | Ryx match | Ryx result |
|---:|---:|---:|---:|
| 0 ms | 0.000132 | 0.000135 | 0.000172 |
| 10 ms | 10.082479 | 10.137111 | 10.163637 |
| 100 ms | 100.212927 | 100.105768 | 100.129599 |
| 300 ms | 300.131263 | 300.198490 | 300.103390 |
| 500 ms | 500.083601 | 500.075225 | 500.100301 |
| 1,000 ms | 1000.178457 | 1000.071741 | 1000.183667 |

With a 500 ms wait, manual and ryx match both finish in about 500 ms. With a 1,000 ms wait, both finish in about one second. The differences between rows are operating system timer and wake-up variability.

### Reading the numbers

A nanosecond is one billionth of a second. The overhead is stated both ways because both matter: the parse failure path goes from 8.22 ns to 17.35 ns, which is +111% relative and 9.13 ns absolute. A 7 ns overhead on a 500 ms operation is about 0.0000014% extra elapsed time.

Percentiles come from a separate pass that times each event, clock reads included. Allocation counts come from separate executables that intercept the C++ allocation functions, so zero allocations means the measured workflow makes no calls to them. Requested bytes are cumulative requests, not peak memory.

Each fast sample is 500,000 events or orders. Five samples are recorded per implementation and scenario, and the median is reported. Warm-up runs precede measurement and implementation order rotates between rounds.

The full methodology, latency distributions and source layout are in [benchmarks/README.md](benchmarks/README.md).

```sh
just bench                  # everything
just bench-trading          # latency, throughput, allocations
just bench-payments         # fast and delayed payments
just bench-payments-fast    # sync and async, no delays
just bench-delays           # simulated service latency
just bench 1000000          # operations per sample
CXX=g++ just bench          # pick the compiler
```

A full run includes about 17 seconds of intentional waits.

### Why it's this fast

- A sync chain inlines into a flat sequence of `if (!res) goto error;` jumps at `-O2`/`-O3` on GCC and Clang, identical to handwritten code.
- A five-stage chain of stateless lambdas is 1 byte. Every stage is `[[no_unique_address]]`.
- There are no virtual functions, `std::function` wrappers or type erasure. Every `.next()` is a direct, inlineable template call.
- Tags and messages are compile-time strings. Nothing is compared, hashed or looked up at runtime, and they take no per-instance storage.
- A chain without `.ctx()` stores no context. With context, nothing is assembled until a step fails.
- Sync chains allocate no executor frames. Async chains, nested children included, run in one flat coroutine with no scheduler or worker pool.
- Nested chains compose reusable operations without intermediate result materialization or intermediate error handlers.

## Lifetimes and ownership

A chain is lazy and stores its callables by value.

- Anything a callable captures by reference has to stay alive until execution finishes.
- Intermediate results stay alive through the final handler, across async suspension included.
- A `std::string_view` pointing into an intermediate result should become an owned `std::string` before the chain finishes, so the caller can use it afterwards.
- `.ctx(text)` copies the text. The original doesn't need to outlive the call.
- Tasks are move-only and consumable once. Use `co_await std::move(pending)`.
- A named chain is consumed with `std::move(chain)`.
- Operations completed before a failure aren't rolled back. Use RAII.

## Limits

- Ryx doesn't print, log or serialize failures. The application owns presentation.
- Ryx has no scheduler, worker pool or parallelism. Async execution is sequential.
- Ryx doesn't convert exceptions into tagged failures. An exception escaping a stage propagates normally, and wrapping it at the call site makes it typed.
- A chain has no `.resolve()`, `.result()`, `.done()`, `.unwrap()` or `.expect()`. It's consumed by assigning it to a `ryx::Result`, with `.match()`, or with `co_await`.
- A tagged operation returns a supported result type. Plain values are rejected.
- Tags are unique across the whole chain, nested chains included. Each tagged operation takes at most one non-empty message.
- Editor autocomplete for string-literal tags isn't provided. The compiler does the validation.
- Nesting depth and context count have no fixed limit. Template instantiation depth, compile time and memory bound extreme chains.
- Runtime context construction can allocate, including when the chain succeeds.
- The first `.ctx()` on a chain changes its type.

## License

Apache-2.0