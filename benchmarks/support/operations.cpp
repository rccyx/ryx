#include "operations.hpp"

namespace bench {
Expected step(Step input)
{
  if (input.index == input.fail) {
    return std::unexpected(input.index + 1);
  }
  return input.value + 1;
}

ryx::task<Expected> async_step(Step input)
{
  co_return step(input);
}

Word failure_code(int cause, std::size_t contexts)
{
  return Word{1'000'000'000} + static_cast<Word>(cause) +
         Word{100} * static_cast<Word>(contexts);
}
} // namespace bench
