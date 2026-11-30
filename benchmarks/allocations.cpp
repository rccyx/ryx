#include "allocations.hpp"

#include <cstdlib>
#include <new>

namespace {

bool active = false;
bench::Allocations allocations{};

void _record(std::size_t size)
{
  if (active) {
    ++allocations.calls;
    allocations.bytes += size;
  }
}

void* _allocate(std::size_t size)
{
  void* memory = std::malloc(size == 0 ? 1 : size);
  if (memory == nullptr) {
    std::abort();
  }
  _record(size);
  return memory;
}

void* _allocate_aligned(std::size_t size, std::align_val_t alignment)
{
  void* memory = nullptr;
  if (posix_memalign(&memory, static_cast<std::size_t>(alignment),
                     size == 0 ? 1 : size) != 0) {
    std::abort();
  }
  _record(size);
  return memory;
}

} // namespace

void* operator new(std::size_t size)
{
  return _allocate(size);
}

void* operator new[](std::size_t size)
{
  return _allocate(size);
}

void* operator new(std::size_t size, std::align_val_t alignment)
{
  return _allocate_aligned(size, alignment);
}

void* operator new[](std::size_t size, std::align_val_t alignment)
{
  return _allocate_aligned(size, alignment);
}

void operator delete(void* memory) noexcept
{
  std::free(memory);
}

void operator delete[](void* memory) noexcept
{
  std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept
{
  std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept
{
  std::free(memory);
}

void operator delete(void* memory, std::align_val_t) noexcept
{
  std::free(memory);
}

void operator delete[](void* memory, std::align_val_t) noexcept
{
  std::free(memory);
}

void operator delete(void* memory, std::size_t, std::align_val_t) noexcept
{
  std::free(memory);
}

void operator delete[](void* memory, std::size_t, std::align_val_t) noexcept
{
  std::free(memory);
}

namespace bench {

void start_allocations()
{
  allocations = {};
  active = true;
}

Allocations stop_allocations()
{
  active = false;
  return allocations;
}

} // namespace bench
