#include "ryx/ryx.hpp"

#include "check.hpp"
#include "started_coroutine.hpp"

#if defined(_MSC_VER) && defined(_HAS_EXCEPTIONS) && !_HAS_EXCEPTIONS
#  include <csignal>
#endif
#include <cstdlib>
#include <exception>
#include <expected>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

void _exit_on_terminate()
{
  // MSVC's exception-free STL uses abort instead of the terminate handler.
#if defined(_MSC_VER) && defined(_HAS_EXCEPTIONS) && !_HAS_EXCEPTIONS
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  const auto handler = []([[maybe_unused]] int signal) {
    std::_Exit(91);
  };
  check(std::signal(SIGABRT, handler) != SIG_ERR);
#else
  std::set_terminate([] { std::_Exit(91); });
#endif
}

void terminate_from_match()
{
  ryx::run<"ReadFailed">([]() -> std::expected<void, std::errc> {
    return std::unexpected(std::errc::io_error);
  }).match([] { check(false); }, ryx::on<"ReadFailed">([](const auto& failure) {
             check(failure.cause == std::errc::io_error);
             _exit_on_terminate();
             std::terminate();
           }));
}

ryx::task<int> _read_once()
{
  co_return 42;
}

StartedCoroutine _await_value(ryx::task<int>& pending)
{
  check(co_await std::move(pending) == 42);
}

void await_consumed_task()
{
  auto pending = _read_once();
  check(_await_value(pending).done());
  _exit_on_terminate();
  static_cast<void>(_await_value(pending));
}

} // namespace

int main(int argc, char** argv)
{
  if (argc != 2) {
    return 2;
  }
  const std::string_view scenario = argv[1];
  if (scenario == "terminate_from_match") {
    terminate_from_match();
  }
  else if (scenario == "await_consumed") {
    await_consumed_task();
  }
  return 2;
}
