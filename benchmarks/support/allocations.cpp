#include "allocations.hpp"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <memory>
#include <new>

namespace {
struct Header
{
  void* base;
  std::size_t bytes;
  bool tracked;
};
bench::AllocationStats stats;
bool active = false;

void* _allocate(std::size_t size, std::size_t alignment)
{
  alignment = std::max(alignment, alignof(Header));
  const auto actual = std::max(size, std::size_t{1});
  if (actual >
      std::numeric_limits<std::size_t>::max() - sizeof(Header) - alignment)
  {
    std::abort();
  }
  auto space = actual + alignment - 1;
  void* base = std::malloc(space + sizeof(Header));
  if (base == nullptr) {
    std::abort();
  }
  void* ptr = static_cast<char*>(base) + sizeof(Header);
  if (std::align(alignment, actual, ptr, space) == nullptr) {
    std::abort();
  }
  auto* header =
      reinterpret_cast<Header*>(static_cast<char*>(ptr) - sizeof(Header));
  std::construct_at(header, Header{base, size, active});
  if (active) {
    ++stats.calls;
    stats.bytes += size;
    stats.live += size;
    stats.peak = std::max(stats.peak, stats.live);
  }
  return ptr;
}

void _release(void* ptr) noexcept
{
  if (ptr == nullptr) {
    return;
  }
  const auto* header =
      reinterpret_cast<Header*>(static_cast<char*>(ptr) - sizeof(Header));
  if (header->tracked) {
    stats.live -= header->bytes;
  }
  std::free(header->base);
}
} // namespace

void* operator new(std::size_t size)
{
  return _allocate(size, alignof(std::max_align_t));
}
void* operator new[](std::size_t size)
{
  return ::operator new(size);
}
void* operator new(std::size_t size, std::align_val_t alignment)
{
  return _allocate(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment)
{
  return ::operator new(size, alignment);
}
void operator delete(void* ptr) noexcept
{
  _release(ptr);
}
void operator delete[](void* ptr) noexcept
{
  _release(ptr);
}
void operator delete(void* ptr, std::size_t) noexcept
{
  _release(ptr);
}
void operator delete[](void* ptr, std::size_t) noexcept
{
  _release(ptr);
}
void operator delete(void* ptr, std::align_val_t) noexcept
{
  _release(ptr);
}
void operator delete[](void* ptr, std::align_val_t) noexcept
{
  _release(ptr);
}
void operator delete(void* ptr, std::size_t, std::align_val_t) noexcept
{
  _release(ptr);
}
void operator delete[](void* ptr, std::size_t, std::align_val_t) noexcept
{
  _release(ptr);
}

namespace bench {
void start_allocations()
{
  if (active || stats.live != 0) {
    std::abort();
  }
  stats = {};
  active = true;
}
AllocationStats stop_allocations()
{
  active = false;
  if (stats.live != 0 || stats.peak > stats.bytes) {
    std::abort();
  }
  return stats;
}
} // namespace bench
