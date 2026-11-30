#ifndef RYX_BENCH_ALLOCATIONS_HPP
#define RYX_BENCH_ALLOCATIONS_HPP

#include <cstddef>

namespace bench {

struct Allocations
{
  std::size_t calls;
  std::size_t bytes;
};

void start_allocations();
Allocations stop_allocations();

} // namespace bench

#endif // RYX_BENCH_ALLOCATIONS_HPP
