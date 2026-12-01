# Integration test exercises the actual executable and its exit codes.
set(base --data_file "${INPUT}/objects.wkt" --query_file "${INPUT}/queries.csv"
    --output_prefix "${OUTPUT}" --initial_count 4 --insert_fraction 0.25
    --delete_fraction 0.25 --block_size 2 --local_delta_bound 1 --export_answers 1)
execute_process(COMMAND "${BENCH}" ${base} --validate_every 1
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "staged CLI failed: ${stdout} ${stderr}")
endif()
if(NOT stdout MATCHES "checked_queries=9")
    message(FATAL_ERROR "CLI does not report oracle coverage: ${stdout}")
endif()
file(READ "${OUTPUT}.summary.csv" summary)
if(NOT summary MATCHES "query,9," OR NOT summary MATCHES "insert,2," OR NOT summary MATCHES "delete,2,")
    message(FATAL_ERROR "Unexpected summary: ${summary}")
endif()
execute_process(COMMAND "${BENCH}" ${base} --workload_mode replay
    --operations_file "${INPUT}/operations.csv"
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "replay CLI failed: ${stdout} ${stderr}")
endif()
execute_process(COMMAND "${BENCH}" ${base} --workload_mode mixed --mixed_operations 12
    --mixed_query_ratio 0.8 --mixed_insert_ratio 0.1 --mixed_delete_ratio 0.1 --seed 42
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "mixed CLI failed: ${stdout} ${stderr}")
endif()
execute_process(COMMAND "${BENCH}" --data_file "${INPUT}/objects.wkt" --query_file "${INPUT}/queries.wkt"
    --output_prefix "${OUTPUT}_wkt" --initial_count 0 --insert_fraction 1 --delete_fraction 1
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "empty-to-full-to-empty WKT CLI failed: ${stdout} ${stderr}")
endif()
foreach(bad IN ITEMS -1 nan 1junk)
    execute_process(COMMAND "${BENCH}" ${base} --initial_count "${bad}"
        RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    if(NOT code EQUAL 1)
        message(FATAL_ERROR "Invalid count was not rejected: ${bad}")
    endif()
endforeach()
