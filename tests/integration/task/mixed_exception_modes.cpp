#include "ryx/task.hpp"

#include "check.hpp"
#include "no_exceptions_task.hpp"
#include "start_awaiting.hpp"

#include <optional>

#ifdef __cpp_exceptions
static_assert(__cpp_exceptions >= 199711L);
#else
static_assert(false, "the task consumer must compile with exceptions enabled");
#endif

int main()
{
  // a task can cross this boundary only if both translation units agree on its
  // promise layout.
  check(no_exceptions_promise_size() == sizeof(ryx::task<int>::promise_type));
  std::optional<int> value;
  check(capture_awaited(task_from_no_exceptions(), value).done());
  check(value == 42);
}
