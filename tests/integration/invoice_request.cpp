#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>

namespace {

struct Request
{
  ManualEvent query_ready;
  int status = 0;
};

using QueryFailure =
    ryx::Failure<"QueryFailed", std::exception_ptr, "Could not load invoices",
                 std::tuple<std::string, std::string>>;

int _receive_rows(bool connected)
{
  if (!connected) {
    throw std::runtime_error("network timeout");
  }
  return 42;
}

ryx::task<int> _query_invoices(ManualEvent& ready, bool connected)
{
  std::puts("executed query");
  co_await ready;
  try {
    co_return _receive_rows(connected);
  }
  catch (const std::runtime_error&) {
    // cppcheck-suppress missingReturn
    std::throw_with_nested(std::runtime_error("database query failed"));
  }
}

ryx::task<ryx::Result<int, std::exception_ptr>> _load_invoices(ManualEvent& ready,
                                                               bool connected)
{
  try {
    co_return ryx::ok(co_await _query_invoices(ready, connected));
  }
  catch (const std::runtime_error&) {
    co_return ryx::err(std::current_exception());
  }
}

void _print_cause(const std::exception& cause)
{
  std::fprintf(stderr, "  caused by: %s\n", cause.what());
  try {
    std::rethrow_if_nested(cause);
  }
  catch (const std::exception& nested) {
    _print_cause(nested);
  }
}

int _report_query_failure(const QueryFailure& failure)
{
  constexpr auto TAG = QueryFailure::tag();
  constexpr auto MSG = QueryFailure::msg();
  std::fflush(stdout);
  std::fprintf(stderr, "%.*s [%.*s]\n", static_cast<int>(MSG.size()), MSG.data(),
               static_cast<int>(TAG.size()), TAG.data());
  std::apply(
      [](const auto&... frames) {
        (std::fprintf(stderr, "  context: %s\n", frames.c_str()), ...);
      },
      failure.ctx);
  try {
    std::rethrow_exception(failure.cause);
  }
  catch (const std::runtime_error& cause) {
    _print_cause(cause);
  }
  return 1;
}

StartedCoroutine _serve(Request& request, bool connected)
{
  const auto unexpected_failure = [](const auto&) {
    return 2;
  };
  request.status =
      co_await ryx::run<"PrepareFailed">([]() -> ryx::Result<void, std::errc> {
        std::puts("executed prepare");
        return ryx::ok();
      })
          .next([&] {
            return ryx::run<"QueryFailed">([&] {
                     return _load_invoices(request.query_ready, connected);
                   })
                .msg<"Could not load invoices">()
                .ctx("reading invoice rows");
          })
          .next<"PublishFailed">([](int rows) -> ryx::Result<void, std::errc> {
            std::printf("executed publish: %d invoices\n", rows);
            return ryx::ok();
          })
          .ctx("serving invoice request")
          .match([] { return 0; }, ryx::on<"PrepareFailed">(unexpected_failure),
                 ryx::on<"QueryFailed">(_report_query_failure),
                 ryx::on<"PublishFailed">(unexpected_failure));
}

} // namespace

int main(int argc, char** argv)
{
  const bool connected = argc == 2 && std::string_view(argv[1]) == "--success";
  Request request;
  const auto serve = _serve(request, connected);
  check(!serve.done() && request.query_ready.has_waiter());
  std::puts("resuming query");
  request.query_ready.signal();
  check(serve.done());
  return request.status;
}
