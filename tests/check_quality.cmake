function(check_quality expected_status log)
  execute_process(COMMAND "${CLI}" check "${LOG_DIR}/${log}" ${ARGN}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors
  )
  if(NOT status STREQUAL expected_status)
    message(FATAL_ERROR "Expected check exit ${expected_status}, got ${status}\n${output}${errors}")
  endif()
  set(report "${output}${errors}" PARENT_SCOPE)
endfunction()

set(small sample_log_small.ulg)
check_quality(3 ${small} --max-dropout-ms 29 --min-samples sensor_combined 1299)
if(NOT report MATCHES "FAIL maximum dropout 30 ms [(]limit 29 ms[)]" OR
   NOT report MATCHES "FAIL topic sensor_combined [(]0[)] samples 1298 [(]minimum 1299[)]")
  message(FATAL_ERROR "Expected both policy failures\n${report}")
endif()

check_quality(0 ${small} --max-dropout-ms 30 --min-samples sensor_combined 1298)
if(NOT report MATCHES "PASS maximum dropout 30 ms [(]limit 30 ms[)]" OR
   NOT report MATCHES "PASS topic sensor_combined [(]0[)] samples 1298 [(]minimum 1298[)]")
  message(FATAL_ERROR "Expected both inclusive thresholds to pass\n${report}")
endif()

check_quality(0 sample.ulg --max-dropout-ms 62)
if(NOT report MATCHES "PASS maximum dropout 62 ms [(]limit 62 ms[)]")
  message(FATAL_ERROR "Expected to check the largest of four dropouts\n${report}")
endif()

check_quality(0 sample_logging_tagged_and_default_params.ulg --max-dropout-ms 0)
if(NOT report MATCHES "PASS maximum dropout 0 ms [(]limit 0 ms[)]")
  message(FATAL_ERROR "Expected a zero maximum for a recording with no dropouts\n${report}")
endif()

check_quality(0 ${small} --min-samples telemetry_status 8 --instance 1)
if(NOT report MATCHES "PASS topic telemetry_status [(]1[)] samples 8 [(]minimum 8[)]")
  message(FATAL_ERROR "Expected to check the selected topic instance\n${report}")
endif()

check_quality(3 ${small} --min-samples telemetry_status 0 --instance 2)
if(NOT report MATCHES "FAIL topic telemetry_status [(]2[)] missing [(]0 samples, minimum 0[)]")
  message(FATAL_ERROR "Expected a missing topic instance to fail\n${report}")
endif()

check_quality(2 ${small} --max-dropout-ms -1)
check_quality(2 ${small} --instance 1 --max-dropout-ms 30)
check_quality(2 ${small})
check_quality(1 missing.ulg --max-dropout-ms 30)
if(NOT report MATCHES "Cannot open log")
  message(FATAL_ERROR "Expected a file error for a missing recording\n${report}")
endif()

function(check_quality_json expected_status expected_output error_pattern log)
  execute_process(COMMAND "${CLI}" check "${LOG_DIR}/${log}" --json ${ARGN}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors
  )
  if(NOT status STREQUAL expected_status OR NOT output STREQUAL expected_output
     OR NOT errors MATCHES "${error_pattern}")
    message(FATAL_ERROR "Unexpected quality JSON (exit ${status})\n${output}${errors}")
  endif()
endfunction()

set(dropout_pass [=[{"kind":"max_dropout","observed_ms":30,"limit_ms":30,"passed":true}]=])
set(samples_pass [=[{"kind":"min_samples","topic":"sensor_combined","instance":0,"present":true,"observed_samples":1298,"minimum_samples":1298,"passed":true}]=])
check_quality_json(0
  "{\"schema_version\":1,\"passed\":true,\"checks\":[${dropout_pass},${samples_pass}]}\n" "^$" ${small}
  --max-dropout-ms 30 --min-samples sensor_combined 1298)

set(dropout_fail [=[{"kind":"max_dropout","observed_ms":30,"limit_ms":29,"passed":false}]=])
check_quality_json(3
  "{\"schema_version\":1,\"passed\":false,\"checks\":[${dropout_fail},${samples_pass}]}\n" "^$" ${small}
  --max-dropout-ms 29 --min-samples sensor_combined 1298)

set(missing_instance [=[{"kind":"min_samples","topic":"telemetry_status","instance":2,"present":false,"observed_samples":0,"minimum_samples":0,"passed":false}]=])
check_quality_json(3
  "{\"schema_version\":1,\"passed\":false,\"checks\":[${missing_instance}]}\n" "^$" ${small}
  --min-samples telemetry_status 0 --instance 2)

set(quoted_topic [=[{"kind":"min_samples","topic":"odd\"topic","instance":0,"present":false,"observed_samples":0,"minimum_samples":0,"passed":false}]=])
check_quality_json(3
  "{\"schema_version\":1,\"passed\":false,\"checks\":[${quoted_topic}]}\n" "^$" ${small}
  --min-samples "odd\"topic" 0)

check_quality_json(1 "" "Cannot open log" missing.ulg --max-dropout-ms 30)
check_quality_json(2 "" "Usage:" ${small})

if(EXISTS "/dev/full")
  foreach(minimum IN ITEMS 1298 1299)
    execute_process(COMMAND "${CLI}" check "${LOG_DIR}/${small}"
      --min-samples sensor_combined ${minimum}
      RESULT_VARIABLE status OUTPUT_FILE "/dev/full" ERROR_VARIABLE error
    )
    if(NOT status STREQUAL "1" OR NOT error MATCHES "Cannot write quality report")
      message(FATAL_ERROR "Expected a check output error for minimum ${minimum}, got ${status}\n${error}")
    endif()
  endforeach()
  execute_process(COMMAND "${CLI}" check "${LOG_DIR}/${small}" --json --max-dropout-ms 30
    RESULT_VARIABLE status OUTPUT_FILE "/dev/full" ERROR_VARIABLE error
  )
  if(NOT status STREQUAL "1" OR NOT error MATCHES "Cannot write quality report")
    message(FATAL_ERROR "Expected a quality JSON output error, got ${status}\n${error}")
  endif()
endif()
