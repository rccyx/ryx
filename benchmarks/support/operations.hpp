#ifndef RYX_BENCH_OPERATIONS_HPP
#define RYX_BENCH_OPERATIONS_HPP

#include "ryx/task.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>

namespace bench {
using Word = std::uint64_t;
using Expected = std::expected<Word, int>;

struct Step
{
  Word value;
  int index;
  int fail;
};

Expected step(Step input);
ryx::task<Expected> async_step(Step input);
Word failure_code(int cause, std::size_t contexts);
} // namespace bench
#endif
