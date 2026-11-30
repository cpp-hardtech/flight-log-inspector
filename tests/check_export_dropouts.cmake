function(run_export expected_status expected_csv expected_error)
  execute_process(COMMAND "${CLI}" export-dropouts ${ARGN}
    RESULT_VARIABLE status OUTPUT_VARIABLE csv ERROR_VARIABLE error
  )
  if(NOT status STREQUAL expected_status OR NOT csv STREQUAL expected_csv)
    message(FATAL_ERROR "Expected exit ${expected_status} and CSV [${expected_csv}], got ${status}\n${csv}${error}")
  endif()
  if(expected_error STREQUAL "")
    if(NOT error STREQUAL "")
      message(FATAL_ERROR "Unexpected stderr\n${error}")
    endif()
  elseif(NOT error MATCHES "${expected_error}")
    message(FATAL_ERROR "Expected stderr to contain '${expected_error}'\n${error}")
  endif()
endfunction()

set(header "dropout_index,duration_ms\n")
run_export(0 "${header}0,0\n1,26\n2,31\n3,62\n" "" "${LOG_DIR}/sample.ulg")
run_export(0 "${header}0,30\n" "" "${LOG_DIR}/sample_log_small.ulg")
run_export(0 "${header}" "" "${LOG_DIR}/sample_logging_tagged_and_default_params.ulg")
run_export(1 "" "Cannot open log" "${LOG_DIR}/missing.ulg")
run_export(2 "" "Usage")
run_export(2 "" "Usage" "${LOG_DIR}/sample.ulg" extra)

if(EXISTS "/dev/full")
  execute_process(COMMAND "${CLI}" export-dropouts "${LOG_DIR}/sample.ulg"
    RESULT_VARIABLE status OUTPUT_FILE "/dev/full" ERROR_VARIABLE error
  )
  if(NOT status STREQUAL "1" OR NOT error MATCHES "Cannot write dropout CSV")
    message(FATAL_ERROR "Expected an output error, got ${status}\n${error}")
  endif()
endif()
