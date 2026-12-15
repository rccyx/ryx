add_ryx_tests(
  composition.cpp
  expected_composition.cpp
  execution/async_laziness.cpp
  execution/async_segments.cpp
  execution/expected_recovery.cpp
  execution/expected_stages.cpp
  execution/short_circuit.cpp
  execution/void_stages.cpp
  failure/context.cpp
  failure/structured_context.cpp
  failure/terminal_parity.cpp
  failure/messages/async_lifetime.cpp
  failure/messages/metadata.cpp
  failure/messages/per_stage.cpp
  failure/routing.cpp
  failure/typed_causes.cpp
  lifetime/async_child_borrows_parent_storage.cpp
  lifetime/cancellation.cpp
  lifetime/shared_faults.cpp
  lifetime/immovable_values.cpp
  lifetime/sync_match_borrows_storage.cpp
  lifetime/terminal_arguments.cpp
  outcome/async_conversion.cpp
  outcome/construction.cpp
  outcome/payload_forwarding.cpp
  outcome/sync_terminals.cpp
)

if(NOT DISABLE_EXCEPTIONS)
  add_ryx_tests(failure/async_exceptions.cpp failure/sync_exceptions.cpp)
endif()
