#include "ryx/task.hpp"

#include "check.hpp"
#include "started_coroutine.hpp"

#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

struct FailOnExit
{
  ~FailOnExit() noexcept(false)
  {
    throw std::runtime_error("closing the stream failed");
  }
};

struct TransferError
{
  int record;
};

class Record
{
  int& _destructions;
  int _number = 8173;

public:
  explicit Record(int& destructions)
      : _destructions(destructions)
  {
  }

  Record(Record&& source)
      : _destructions(source._destructions)
  {
    throw TransferError{source._number};
  }

  ~Record()
  {
    ++_destructions;
  }
};

ryx::task<std::unique_ptr<int>> _fail_after_return()
{
  const FailOnExit guard;
  co_return std::make_unique<int>(42);
}

StartedCoroutine exception_after_return_reaches_the_awaiter()
{
  try {
    static_cast<void>(co_await _fail_after_return());
  }
  catch (const std::runtime_error& error) {
    check(std::string_view(error.what()) == "closing the stream failed");
    co_return;
  }
  fail_check();
}

ryx::task<Record> _read_record(int& destructions)
{
  co_return destructions;
}

StartedCoroutine failed_output_transfer_releases_the_record_once()
{
  int destructions = 0;
  auto pending = _read_record(destructions);
  try {
    static_cast<void>(co_await std::move(pending));
  }
  catch (const TransferError& error) {
    check(error.record == 8173);
    check(destructions == 1);
    co_return;
  }
  fail_check();
}

} // namespace

int main()
{
  check(exception_after_return_reaches_the_awaiter().done());
  check(failed_output_transfer_releases_the_record_once().done());
}
