#ifndef RYX_TESTS_CHAIN_CALLBACKS_HPP
#define RYX_TESTS_CHAIN_CALLBACKS_HPP

#include <expected>

namespace compile_case {

inline constexpr auto READ = [] {
  return std::expected<int, bool>(42);
};
inline constexpr auto FORWARD = [](int& value) {
  return std::expected<int, bool>(value);
};
inline constexpr auto VALUE = [](int& value) {
  return value;
};
inline constexpr auto FALLBACK = [](auto&) {
  return 0;
};

} // namespace compile_case

#endif // RYX_TESTS_CHAIN_CALLBACKS_HPP
