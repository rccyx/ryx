execute_process(COMMAND "${PROGRAM}" "${ARG}" RESULT_VARIABLE status)
if(NOT status STREQUAL "${EXPECTED_STATUS}")
  message(FATAL_ERROR
    "${PROGRAM} ${ARG} exited ${status}, expected ${EXPECTED_STATUS}"
  )
endif()
