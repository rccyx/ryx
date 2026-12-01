#ifndef RYX_CHAIN_CONTEXT_HPP
#define RYX_CHAIN_CONTEXT_HPP

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ryx::detail {

class Breadcrumbs
{
  using Many = std::vector<std::string>;
  std::variant<std::string, Many> _frames;

public:
  explicit Breadcrumbs(std::string_view text)
      : _frames(std::in_place_type<std::string>, text)
  {
  }

  void append(std::string_view text)
  {
    if (auto* many = std::get_if<Many>(&_frames)) {
      many->emplace_back(text);
      return;
    }
    std::string added(text);
    Many many;
    many.reserve(2);
    many.emplace_back(std::move(std::get<std::string>(_frames)));
    many.emplace_back(std::move(added));
    _frames = std::move(many);
  }

  [[nodiscard]] std::size_t size() const noexcept
  {
    if (const auto* many = std::get_if<Many>(&_frames)) {
      return many->size();
    }
    return 1;
  }

  void move_into(std::span<std::string> frames)
  {
    if (auto* many = std::get_if<Many>(&_frames)) {
      std::ranges::move(*many, frames.begin());
    }
    else {
      frames.front() = std::move(std::get<std::string>(_frames));
    }
  }

  [[nodiscard]] Many take()
  {
    if (auto* many = std::get_if<Many>(&_frames)) {
      return std::move(*many);
    }
    Many frames;
    frames.emplace_back(std::move(std::get<std::string>(_frames)));
    return frames;
  }
};

struct NoContext
{
};

struct Context
{
  Breadcrumbs& frames;
  const Context* parent;
};

constexpr const Context*
_context_pointer([[maybe_unused]] NoContext context) noexcept
{
  return nullptr;
}

constexpr const Context* _context_pointer(const Context* context) noexcept
{
  return context;
}

inline std::vector<std::string> _collect_context(const Context* context)
{
  std::size_t count = 0;
  Breadcrumbs* only = nullptr;
  for (const auto* node = context; node != nullptr; node = node->parent) {
    if (node->frames.size() != 0) {
      count += node->frames.size();
      only = &node->frames;
    }
  }
  if (only == nullptr) {
    return {};
  }
  if (count == only->size()) {
    return only->take();
  }

  std::vector<std::string> frames(count);
  auto remaining = std::span(frames);
  for (const auto* node = context; node != nullptr; node = node->parent) {
    const auto size = node->frames.size();
    if (size != 0) {
      node->frames.move_into(remaining.last(size));
      remaining = remaining.first(remaining.size() - size);
    }
  }
  return frames;
}

} // namespace ryx::detail

#endif // RYX_CHAIN_CONTEXT_HPP
