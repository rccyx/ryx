-> # Ryx

Ryx is a header-only C++23 library for typed error handling and composable, fallible operations. It works with `std::expected`, supports synchronous and asynchronous execution, and preserves the original failure types throughout nested runners.

It requires no external dependencies and supports compilation with exceptions and RTTI disabled.

| API | Purpose |
|---|---|
| `ryx::run<"Tag">(fn)` | Start a runner |
| `.next<"Tag">(fn)` | Append a fallible operation |
| `.next(fn)` | Compose a child runner |
| `.msg<"Text">()` | Attach an optional error message |
| `.ctx(text)` | Attach diagnostic context |
| `.match(ok, errors...)` | Exhaustively handle the outcome |
| `ryx::on<"Tag">(fn)` | Handle a specific failure |
| `ryx::Result<T, E>` | Typed result |
| `ryx::task<T>` | Lazy asynchronous task |
| `ryx::ok(value)` | Successful value |
| `ryx::ok()` | Successful void |
| `ryx::err(cause)` | Failed operation |

Tags identify individual fallible operations.

```cpp
auto config() {
    return ryx::run<"ReadFailed">(read)
        .next<"ParseFailed">(parse)
        .next<"ValidateFailed">(validate);
}
```

Tags are declared directly at the call site. They don't require an enum, class, namespace, registry or any prior declaration.

They are compile-time strings encoded into the failure type.

Two operations can return the exact same error type while remaining distinguishable through their tags.

```cpp
ryx::run<"ReadFailed">(read)
    .next<"WriteFailed">(write);
```

Both operations could return `std::expected<T, std::errc>`. The compiler still distinguishes `ReadFailed` from `WriteFailed`.

Tags must be unique across the entire composed runner, including nested runners.

Misspelled tags, duplicate tags, unknown match arms and missing match arms produce compilation errors.

Editor autocomplete for arbitrary string-literal tags isn't guaranteed by the library. Compile-time validation works independently of the editor.

Messages are optional human-readable descriptions attached to individual tagged operations.

```cpp
auto config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .next<"ParseFailed">(parse)
        .msg<"Invalid configuration format">();
}
```

The tag identifies the operation. The message describes its failure.

Messages are compile-time strings, just like tags. They require no per-instance storage or additional heap allocation. Their text is available through `failure.msg()`.

Each tagged operation accepts at most one message.

The following is valid:

```cpp
ryx::run<"ReadFailed">(read)
    .msg<"Unable to read file">()
    .next<"ParseFailed">(parse)
    .msg<"Invalid file format">();
```

The following fails to compile:

```cpp
ryx::run<"ReadFailed">(read)
    .msg<"Unable to read file">()
    .msg<"Another message">();
```

Omitting the message is valid. Calling `failure.msg()` then returns an empty string view.

An explicitly empty `.msg<"">()` is rejected.

Context describes the larger operation in which a failure occurred.

```cpp
auto config() {
    return ryx::run<"ReadFailed">(read)
        .msg<"Unable to read configuration">()
        .ctx("Loading settings")
        .ctx("Starting application");
}
```

Unlike messages, contexts can contain runtime information.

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

Context strings are copied into owned storage. The original string doesn't need to remain alive after `.ctx()` returns.

There is no fixed context count limit. The practical limit is available memory.

The context stress tests successfully processed more than 4,096 entries.

Context belongs to the entire runner. Its position between operations doesn't restrict it to a particular stage.

```cpp
ryx::run<"ReadFailed">(read)
    .ctx("Reading configuration")
    .next<"ParseFailed">(parse)
    .ctx("Starting application");
```

If reading fails, both context entries are available.

Context-free runners don't store a context vector. Adding the first context changes the runner's internal type.

Runtime context construction can allocate memory, including when the runner eventually succeeds.

Every failure preserves four pieces of information:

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

The actual failure type is:

```cpp
ryx::Failure<
    "ReadFailed",
    std::errc,
    "Unable to read configuration"
>
```

`tag()` and `msg()` return static string views.

`cause` retains its original C++ type. It can be an enum, struct, standard error code, move-only object or another suitable error type.

`ctx` contains owned strings.

Ryx doesn't automatically print, log or serialize failures. The application controls the presentation.

An ordinary tagged operation must return a fallible outcome.

Native C++:

```cpp
std::expected<int, ReadError> read() {
    return 42;
}
```

Native C++ failure:

```cpp
std::expected<int, ReadError> read() {
    return std::unexpected(ReadError::PermissionDenied);
}
```

Using Ryx:

```cpp
ryx::Result<int, ReadError> read() {
    return ryx::ok(42);
}
```

Failure:

```cpp
ryx::Result<int, ReadError> read() {
    return ryx::err(ReadError::PermissionDenied);
}
```

Operations without successful values:

```cpp
ryx::Result<void, ReadError> validate() {
    return ryx::ok();
}
```

Asynchronous operations:

```cpp
ryx::task<ryx::Result<int, ReadError>> read_async() {
    co_return ryx::ok(42);
}
```

The native alternative:

```cpp
ryx::task<std::expected<int, ReadError>> read_async() {
    co_return 42;
}
```

Both `std::expected` and `ryx::Result` can appear in the same runner.

Each subsequent operation receives the previous successful value as an lvalue. A successful void operation calls the next function without arguments.

The value type and error type can change between operations.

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

Since validation returns void, `connect` takes no argument.

Ordinary values such as `int` or `std::string` cannot be returned directly from a tagged operation unless wrapped in a supported result type.

Syntactic sugar:

| Native C++ | Ryx |
|---|---|
| `std::expected<T, E>` | `ryx::Result<T, E>` |
| `return value;` | `return ryx::ok(value);` |
| `return std::unexpected(error);` | `return ryx::err(error);` |
| `return {};` for successful void | `return ryx::ok();` |

`ryx::Result` wraps `std::expected`.

`ryx::ok()` and `ryx::err()` are optional helpers. They are used with an appropriate declared result return type.

For lambdas:

```cpp
auto config = ryx::run<"ReadFailed">(
    []() -> ryx::Result<int, ReadError> {
        return ryx::ok(42);
    }
);
```

The `ok` helper creates a success marker. The declared return type determines the corresponding error type.

`ryx::err()` produces a `std::unexpected`, so it can also be used with native `std::expected`.

Lazy execution:

Creating a runner doesn't execute its operations.

```cpp
auto startup() {
    return ryx::run<"InitFailed">(init)
        .next<"ConnectFailed">(connect)
        .next<"ServeFailed">(serve);
}
```

The returned object describes the operations to execute.

```cpp
auto runner = startup();
```

Nothing has executed yet.

The runner can be composed further or consumed.

Synchronous execution:

```cpp
ryx::Result outcome = startup();
```

Asynchronous execution:

```cpp
auto outcome = co_await startup_async();
```

Direct matching:

```cpp
auto status = startup().match(
    [](auto& value) { return 0; },
    ryx::on<"InitFailed">([](auto& e) { return 1; }),
    ryx::on<"ConnectFailed">([](auto& e) { return 2; }),
    ryx::on<"ServeFailed">([](auto& e) { return 3; })
);
```

A named runner can be consumed with `std::move`.

```cpp
auto runner = startup();

ryx::Result outcome = std::move(runner);
```

There is no `.resolve()`, `.result()`, `.done()`, `.unwrap()` or `.expect()` terminal API.

Composition and nested runners:

Runners can contain other runners.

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

This example assumes `init` returns a successful void outcome. Otherwise, `load_config` must accept the value produced by `init`.

A child runner doesn't require another tag. Its operations already declare their failure tags.

```cpp
.next(load_config)
```

Ordinary fallible functions require a tag:

```cpp
.next<"ConnectFailed">(connect)
```

All nested runners contribute their failure types to the outer runner.

The effective execution sequence is:

```text
InitFailed
    ReadFailed
    ParseFailed
ConnectFailed
```

One exhaustive match handles the entire composed operation:

```cpp
auto status = startup().match(
    [](auto& connection) { return 0; },

    ryx::on<"InitFailed">([](auto& e) { return 1; }),
    ryx::on<"ReadFailed">([](auto& e) { return 2; }),
    ryx::on<"ParseFailed">([](auto& e) { return 3; }),
    ryx::on<"ConnectFailed">([](auto& e) { return 4; })
);
```

The nested runners remain typed structures internally. Their execution and failure contracts are composed into one operation.

There is no fixed nesting limit imposed by Ryx. Compiler template limits, compile time and available resources remain relevant for extremely deep chains.

Short-circuiting:

The first failed operation stops execution.

Consider:

```cpp
auto startup() {
    return ryx::run<"InitFailed">(init)
        .next(load_config)
        .next<"ConnectFailed">(connect)
        .next<"ServeFailed">(serve);
}
```

If configuration parsing fails:

```text
init()       executed successfully
read()       executed successfully
parse()      failed
connect()    skipped
serve()      skipped
```

Only the handler associated with `ParseFailed` executes.

Subsequent callbacks are never invoked. Subsequent asynchronous operations are never started.

Operations completed before the failure aren't rolled back. Normal C++ RAII handles object destruction and resource cleanup.

This provides the equivalent of automatic early returns throughout composed runners.

Error propagation:

Failures automatically propagate through nested runners.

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

Assuming the initialization operations return void, a failure from `read()` propagates through all three runners.

The application can render it as:

```text
Unable to read configuration [ReadFailed]
  context: Starting server
  context: Initializing application
  context: Reading settings
  cause: Permission denied
```

The original failure tag, message and cause are preserved.

Parent context precedes child context. Context from a successful child doesn't leak into failures from later unrelated operations.

The outermost runner handles the failure once.

Composition and propagation work identically across synchronous and asynchronous runners.

Exceptions escaping an operation are propagated separately through normal C++ exception mechanisms. They aren't automatically converted into tagged failures.

Matching and return values:

`.match()` accepts a success callback followed by one handler per failure tag.

Every possible tag must be handled exactly once. Error handlers can appear in any order.

Match handlers can return ordinary C++ values.

Returning integers:

```cpp
auto status = load_config().match(
    [](auto& config) { return 200; },
    ryx::on<"ReadFailed">([](auto& e) { return 404; }),
    ryx::on<"ParseFailed">([](auto& e) { return 400; })
);
```

Returning custom objects:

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

Returning void:

```cpp
load_config().match(
    [](auto& config) { display(config); },
    ryx::on<"ReadFailed">([](auto& e) { log(e); }),
    ryx::on<"ParseFailed">([](auto& e) { log(e); })
);
```

All handlers must agree on their output value type.

Returning an integer from one handler and a string from another produces a compilation error. Heterogeneous outputs can be represented explicitly through a common `std::variant` type.

A match can also return a `ryx::Result` or `std::expected` if all handlers return that same type.

| Type | Tagged operation | Match handler |
|---|---|---|
| Primitive values | No | Yes |
| Strings | No | Yes |
| Custom objects | No | Yes |
| void | No | Yes |
| std::expected | Yes | Yes |
| ryx::Result | Yes | Yes |
| task wrapping a fallible outcome | Yes | Yes |
| task wrapping an ordinary value | No | Yes |
| Child runner | Via untagged next | |

Move-only payloads and causes are supported.

Rendering failures:

If the operations use `std::errc` as their error type:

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

Use it across multiple tags:

```cpp
auto status = load_config().match(
    [](auto& config) { return 0; },
    ryx::on<"ReadFailed">(report),
    ryx::on<"ParseFailed">(report)
);
```

Example output:

```text
Unable to read configuration [ReadFailed]
  context: Loading configuration
  cause: Permission denied
```

The application can instead produce HTTP responses, exit codes, structured logs, telemetry or another application-specific representation.

Asynchronous execution:

An ordinary asynchronous operation returns a `ryx::task` containing a fallible outcome.

```cpp
auto fetch_user() {
    return ryx::run<"TokenFailed">(read_token)
        .next<"FetchFailed">(fetch_user_async)
        .msg<"Unable to fetch user">()
        .next<"ParseFailed">(parse_user)
        .ctx("Loading user");
}
```

The first and third operations are synchronous. The second is asynchronous.

Ryx detects this automatically and makes the entire runner asynchronous.

```cpp
auto outcome = co_await fetch_user();
```

There is no need to manually await individual runner stages.

Nested asynchronous runners work the same way:

```cpp
auto startup() {
    return ryx::run<"InitFailed">(init)
        .next(fetch_user)
        .next<"SaveFailed">(save_user_async)
        .ctx("Starting application");
}
```

Assuming the initialization produces void, the execution sequence is:

```text
init()
read_token()
await fetch_user_async()
parse_user()
await save_user_async()
```

If fetching fails:

```text
Unable to fetch user [FetchFailed]
  context: Starting application
  context: Loading user
  cause: Connection timed out
```

Parsing and saving never execute.

Ryx uses one executor coroutine for the composed asynchronous pipeline, plus the actual user coroutines.

It doesn't introduce an internal scheduler, worker pool or automatic parallelism.

Asynchronous match handlers:

Match handlers can also be asynchronous independently of the runner stages.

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

A single asynchronous handler promotes the complete match to a lazy asynchronous task.

Both synchronous and asynchronous handlers must agree on their underlying output type.

Intermediate values and failures remain alive through asynchronous suspension until their consumers finish.

Direct result inspection:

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

The resulting error type is a `std::variant` of every possible tagged failure.

For the configuration runner, conceptually:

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

The compiler constructs this type automatically.

Direct `.match()` can dispatch failures without constructing this combined variant.

Performance:

Ryx is designed to impose minimal overhead compared with handwritten C++ error propagation.

The compiler generates direct templated function calls and ordinary conditional branches.

Tags and static messages don't require runtime string comparisons, hashing, registration or per-instance storage.

Synchronous runners don't allocate executor frames.

Context-free runners have no context vector.

Ryx's architecture is based on compile-time composition.

A runner stores its callable operations by value. Its type contains the successful output type and every possible failure type.

When execution begins, the compiler-generated pipeline checks each outcome and either passes its value forward or dispatches its original failure.

The implementation uses static dispatch and preserves typed causes. Runtime tag lookup and type-erased callback machinery aren't required.

Nested runners compose reusable operations without forcing intermediate result materialization or intermediate error handlers.

A complete application operation can therefore be expressed as:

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

Every underlying operation retains its failure identity. The final caller receives a complete typed error contract and handles the outcome at the appropriate application boundary.


-> Tags are entirely compile-time
auto config() {
    return ryx::run<"ReadFailed">(read)
        .next<"ParseFailed">(parse)
        .next<"ValidateFailed">(validate);
}


You invent tags on the spot. No enum, registration or string lookup.

The compiler knows every possible failure type, even when multiple operations return the same underlying error type.

Misspell a tag in .match() and compilation fails.



-> auto deploy() {
    return ryx::run<"InitFailed">(initialize)
        .next(load_config)
        .next(authenticate)
        .next<"DeployFailed">(deploy_async)
        .msg<"Deployment failed">()
        .ctx("Deploying service");
}


You can compose increasingly large systems while retaining every underlying failure type, automatic propagation, exhaustive matching and sequential async execution.


-> Zero-overhead, compile-time verified error pipelines for C++23. Fuses sync operations and coroutines into a single flat state machine with exhaustive failure matching and zero-allocation context breadcrumbs.

compile-time execution engine that fuses heterogeneous sync and async steps into a single, flat, zero-overhead state machine.

-> Instead of nesting if (!res) return std::unexpected(...) checks or merging distinct errors into a single flat enum, ryx lets you chain fallible steps together, attach compile-time string tags to each step, accumulate contextual breadcrumbs on failure, and exhaustively pattern-match on every possible failure mode at the end.


FixedString<N>: Uses C++20/23 non-type template parameters (NTTPs) so string literals like "parse" or "load_config" become part of the C++ type system.

Duplicate Tag Prevention: Tags<Entries...> uses multiple inheritance (TagSet inheriting from TagKey<Tag>...) to enforce at compile time that every stage in a pipeline has a unique tag ("ryx requires unique tags across the chain").


Exhaustive .match(...): When resolving a pipeline with .match(ok_handler, ryx::on<"tag1">(...), ...), Tags::COVERS<Arms...> verifies via pointer convertibility that you provided exact 1-to-1 coverage for every failure tag produced by the chain—and that every branch returns the same type.


Automatic Async Promotion: If any stage or .match handler returns a ryx::task<T>, the entire chain promotes to ASYNC = true. It becomes co_await-able and executes inside AsyncExecutor::run using a C++17 fold expression ((co_await StepAwaiter<Run, I>{run} && ...)), short-circuiting as soon as any step fails.

Flat Coroutine State (AsyncRun & Held<T>): Rather than allocating nested coroutines for nested sub-pipelines (.next(sub_chain_fn)), Execution<Plan, Error> flattens the entire pipeline tree—including nested child chains—into a single contiguous struct (StepRef indexed at compile time via locate<I>()). Held<T> manages aligned raw storage (std::byte) with placement-new so immovable awaiters and std::expected values live directly inside the single outer coroutine frame.


Lazy Error Context Breadcrumbs (context.hpp)
Attaching .ctx("...") stores context frames on the chain.

While the pipeline succeeds, context pointers are merely passed down the stack as a lightweight singly-linked list (Context nodes) with zero heap allocations on the hot path.

Only when a step actually fails does _collect_context() walk the linked list to materialize the std::vector<std::string> breadcrumb trail inside Failure<Tag, E, Message>.



-> it treats a pipeline as a static compile-time tree of types, rather than a runtime list of type-erased callbacks (std::function).

Because the compiler knows the exact sequence of stages, their return types, and whether they are sync or async before the program ever runs, ryx can lay out all memory in advance and compile away the abstraction.


-> 
When you write ryx::run<"a">(f1).next<"b">(f2).next<"c">(f3), you are not pushing lambdas into a std::vector. You are nesting structs inside structs:

C++


Stage<
  Stage<
    Stage<Start, Tagged<"a", F1>>,
    Tagged<"b", F2>
  >,
  Tagged<"c", F3>
>
[[no_unique_address]] Everywhere: Every Stage, Tagged operation, and Arm marks its callable and empty states (Start, Empty) with [[no_unique_address]]. If your stages use stateless lambdas or function pointers, a 5-stage Chain object takes 1 byte on the stack—the exact same size as an empty struct.

Zero Type Erasure: There are no virtual functions (virtual) and no std::function wrappers. Every .next() call is a direct, inlineable template call.


Why Synchronous Chains Have Zero Overhead
If none of your stages return a ryx::task<T>, Chain::ASYNC evaluates to false at compile time.

When you convert the chain to Result or call .match(), it runs Stage::sync:

It walks from I = 0 to COUNT using compile-time recursion (sync<R, I + 1>).

Each step evaluates auto outcome = _invoke(op.fn, input).

If outcome is an error, it immediately invokes route.error(failure) and unwinds the stack—skipping all remaining stages.

Because every call is a static template instantiation, an optimizing compiler (GCC/Clang with -O2/-O3) inlines the entire pipeline into a flat sequence of if (!res) goto error; jumps—identical to hand-written C++ code.


-> Lazy Context Breadcrumbs (Zero Cost on the Happy Path)
Error context strings (.ctx("loading user profile")) are notoriously expensive in libraries that eagerly format or copy strings at every layer. ryx makes them pay-as-you-fail:

No Context = Zero Bytes: If a chain never calls .ctx(), Chain<Pipeline, false> replaces std::vector<std::string> _ctx with Empty ([[no_unique_address]]).

Singly-Linked Stack Nodes: When .ctx() is used, entering a nested sub-chain doesn't merge vectors. It creates a stack-allocated Context{frames, parent_ptr} node pointing to the outer chain's Context.

Materialize Only on Failure: Only when an operation actually returns an error does _collect_context() walk the parent pointers to allocate and populate the std::vector<std::string> inside Failure. Even better: if only one scope had context frames, _collect_context() moves that single vector directly (return std::move(*only)) without copying strings.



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
