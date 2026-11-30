set(case_dir "${CMAKE_CURRENT_BINARY_DIR}/subcommand-name-collision")
file(MAKE_DIRECTORY "${case_dir}")

foreach(command IN ITEMS check diff-params export-topic)
  configure_file("${LOG}" "${case_dir}/${command}" COPYONLY)
  execute_process(COMMAND "${CLI}" "${command}" WORKING_DIRECTORY "${case_dir}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
  )
  if(NOT status STREQUAL "2" OR NOT output STREQUAL ""
     OR NOT error MATCHES "^Usage: flight-log-inspector")
    message(FATAL_ERROR "Bare ${command} did not report invalid arguments (exit ${status})\n${error}")
  endif()

  execute_process(COMMAND "${CLI}" "./${command}" WORKING_DIRECTORY "${case_dir}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error
  )
  string(FIND "${output}" "sensor_combined (0)   -  1298" topic)
  if(NOT status STREQUAL "0" OR topic EQUAL -1 OR NOT error STREQUAL "")
    message(FATAL_ERROR "Explicit path ./${command} was not inspected (exit ${status})\n${error}")
  endif()
endforeach()
