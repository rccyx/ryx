#ifndef RYX_BENCH_TRADING_WORKFLOW_HPP
#define RYX_BENCH_TRADING_WORKFLOW_HPP

#include "market.hpp"

namespace bench::trading {

Outcome manual(Request request);
Outcome match(Request request);
Outcome materialized(Request request);
Outcome native(Request request);
Outcome manual_tagged(Request request);

} // namespace bench::trading

#endif // RYX_BENCH_TRADING_WORKFLOW_HPP
