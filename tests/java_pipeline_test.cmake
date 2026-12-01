# Optional source-build and Java-generated-query -> DELI integration test.
file(MAKE_DIRECTORY "${OUTPUT}/classes")
execute_process(COMMAND "${JAVAC}" --release 11 -cp "${JTS_JAR}"
    -d "${OUTPUT}/classes" "${SOURCE}"
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "Java source compile failed: ${stdout} ${stderr}")
endif()
set(classpath "${OUTPUT}/classes:${JTS_JAR}")
foreach(pass IN ITEMS first repeat)
    execute_process(COMMAND "${JAVA}" -cp "${classpath}" org.glin.repro.JtsKnnQueryGenerator
        --data_file "${INPUT}" --limit 16 --query_count 8 --selectivities "25%,50%"
        --seed 42 --output_prefix "${OUTPUT}/${pass}"
        RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
    if(NOT code EQUAL 0 OR NOT stdout MATCHES "loaded=16 parse_errors=0")
        message(FATAL_ERROR "Java generation failed: ${stdout} ${stderr}")
    endif()
endforeach()
foreach(tag IN ITEMS 25pct 50pct)
    file(SHA256 "${OUTPUT}/first_${tag}.csv" first)
    file(SHA256 "${OUTPUT}/repeat_${tag}.csv" repeat)
    if(NOT first STREQUAL repeat)
        message(FATAL_ERROR "Seeded Java output was not reproducible: ${tag}")
    endif()
    file(STRINGS "${OUTPUT}/first_${tag}.csv" rows)
    list(LENGTH rows row_count)
    if(NOT row_count EQUAL 9)
        message(FATAL_ERROR "Expected eight queries and one header: ${tag}")
    endif()
endforeach()
file(READ "${OUTPUT}/first_25pct.csv" generated)
if(NOT generated MATCHES ",4,jts_strtree_knn")
    message(FATAL_ERROR "Expected k=ceil(0.25*16)=4")
endif()
file(READ "${OUTPUT}/first_50pct.csv" generated)
if(NOT generated MATCHES ",8,jts_strtree_knn")
    message(FATAL_ERROR "Expected k=ceil(0.5*16)=8")
endif()
execute_process(COMMAND "${BENCH}" --data_file "${INPUT}"
    --query_file "${OUTPUT}/first_25pct.csv" --initial_count 8
    --insert_fraction 0.25 --delete_fraction 0.25 --validate_every 1
    --output_prefix "${OUTPUT}/evaluation"
    RESULT_VARIABLE code OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
if(NOT code EQUAL 0 OR NOT stdout MATCHES "checked_queries=24/24 missing_ids=0 extra_ids=0")
    message(FATAL_ERROR "Java-to-DELI evaluation failed: ${stdout} ${stderr}")
endif()
message(STATUS "Java query generation and 24 checked DELI queries passed")
