#ifndef RYX_BENCH_ALLOCATIONS_HPP
#define RYX_BENCH_ALLOCATIONS_HPP
#include <cstddef>
namespace bench {
struct AllocationStats
{
  std::size_t calls = 0;
  std::size_t bytes = 0;
  std::size_t live = 0;
  std::size_t peak = 0;
};
void start_allocations();
AllocationStats stop_allocations();
} // namespace bench
#endif
