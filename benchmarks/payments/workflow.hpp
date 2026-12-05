#ifndef RYX_BENCH_WORKFLOW_HPP
#define RYX_BENCH_WORKFLOW_HPP

#include "order.hpp"

namespace bench {

struct DelayedRequest
{
  Request order;
  std::chrono::milliseconds delay;
};

Receipt manual(Request request);
Receipt match(Request request);
Receipt materialized(Request request);
Receipt native(Request request);
Receipt manual_tagged(Request request);
Receipt manual_async(Request request);
Receipt match_async(Request request);
Receipt materialized_async(Request request);
Receipt native_async(Request request);
Receipt manual_tagged_async(Request request);
Receipt manual_delayed(DelayedRequest request);
Receipt match_delayed(DelayedRequest request);
Receipt materialized_delayed(DelayedRequest request);

} // namespace bench

#endif // RYX_BENCH_WORKFLOW_HPP
