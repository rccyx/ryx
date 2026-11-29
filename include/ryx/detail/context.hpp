#ifndef RYX_DETAIL_CONTEXT_HPP
#define RYX_DETAIL_CONTEXT_HPP

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace ryx::detail {

struct Context
{
  std::vector<std::string>& frames;
  const Context* parent;
};

inline void _append_context(std::vector<std::string>& frames,
                            const Context* context)
{
  if (context == nullptr) {
    return;
  }
  _append_context(frames, context->parent);
  for (auto& text : context->frames) {
    frames.emplace_back(std::move(text));
  }
}

inline std::vector<std::string> _collect_context(const Context* context)
{
  std::size_t count = 0;
  std::vector<std::string>* only = nullptr;
  for (const auto* node = context; node != nullptr; node = node->parent) {
    if (!node->frames.empty()) {
      count += node->frames.size();
      only = &node->frames;
    }
  }
  if (only == nullptr) {
    return {};
  }
  if (count == only->size()) {
    return std::move(*only);
  }

  std::vector<std::string> frames;
  frames.reserve(count);
  _append_context(frames, context);
  return frames;
}

} // namespace ryx::detail

#endif // RYX_DETAIL_CONTEXT_HPP
