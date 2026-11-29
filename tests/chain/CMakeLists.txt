foreach(suite IN ITEMS sync_execution async_execution async_lifetimes composition
                       failure_context result_values executor messages context_limits)
  add_ryx_test(ryx_chain_${suite} ${suite}.cpp)
endforeach()
