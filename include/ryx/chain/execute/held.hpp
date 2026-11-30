#ifndef RYX_CHAIN_EXECUTE_HELD_HPP
#define RYX_CHAIN_EXECUTE_HELD_HPP

#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace ryx::detail {

struct Empty
{
};

// direct construction is needed for immovable expected payloads and awaiters.
template <class T> class Held
{
  alignas(T) std::byte _storage[sizeof(T)];
  static constexpr bool TRACK = !std::is_trivially_destructible_v<T>;
  [[no_unique_address]] std::conditional_t<TRACK, bool, Empty> _live{};

public:
  Held() noexcept;
  Held(const Held&) = delete;
  Held& operator=(const Held&) = delete;

  ~Held()
    requires TRACK
  {
    reset();
  }

  ~Held()
    requires(!TRACK)
  = default;

  T& get() noexcept
  {
    return *std::launder(reinterpret_cast<T*>(_storage));
  }

  template <class Fn> void construct(Fn&& fn)
  {
    ::new (static_cast<void*>(_storage)) T(std::forward<Fn>(fn)());
    if constexpr (TRACK) {
      _live = true;
    }
  }

  void reset() noexcept
  {
    if constexpr (TRACK) {
      if (_live) {
        std::destroy_at(&get());
        _live = false;
      }
    }
  }
};

// an out-of-class default keeps value-initialization from clearing the storage.
template <class T> Held<T>::Held() noexcept = default;

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_HELD_HPP
