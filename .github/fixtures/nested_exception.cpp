#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string_view>

namespace {

struct QueryError : std::runtime_error, std::nested_exception
{
  using std::runtime_error::runtime_error;
};

void _query()
{
  try {
    throw std::runtime_error("network timeout");
  }
  catch (const std::runtime_error&) {
    throw QueryError("database query failed");
  }
}

} // namespace

int main()
{
  std::exception_ptr outer;
  try {
    _query();
  }
  catch (const QueryError&) {
    outer = std::current_exception();
  }
  if (!outer) {
    return 1;
  }
  try {
    std::rethrow_exception(outer);
  }
  catch (const QueryError& error) {
    const auto nested = error.nested_ptr();
    if (!nested) {
      std::fputs("nested exception pointer is empty\n", stderr);
      return 1;
    }
    try {
      std::rethrow_exception(nested);
    }
    catch (const std::runtime_error& cause) {
      return std::string_view(cause.what()) == "network timeout" ? 0 : 1;
    }
  }
  return 1;
}
