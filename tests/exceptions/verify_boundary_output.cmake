set(expected_stdout "executed prepare\nexecuted query\nresuming query\n")
if(SCENARIO STREQUAL "success")
  set(args --success)
  set(expected_status 0)
  string(APPEND expected_stdout "executed publish: 42 invoices\n")
  set(expected_stderr "")
else()
  set(expected_status 1)
  set(expected_stderr [=[
Could not load invoices [QueryFailed]
  context: serving invoice request
  context: reading invoice rows
  caused by: database query failed
  caused by: network timeout
]=])
endif()

execute_process(
  COMMAND "${PROGRAM}" ${args}
  RESULT_VARIABLE status
  OUTPUT_VARIABLE stdout
  ERROR_VARIABLE stderr
)
if(NOT status STREQUAL "${expected_status}" OR
   NOT stdout STREQUAL "${expected_stdout}" OR
   NOT stderr STREQUAL "${expected_stderr}")
  message(FATAL_ERROR
    "${SCENARIO} exited ${status}, expected ${expected_status}\n"
    "stdout:\n${stdout}expected stdout:\n${expected_stdout}"
    "stderr:\n${stderr}expected stderr:\n${expected_stderr}")
endif()
