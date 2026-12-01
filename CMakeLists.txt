cmake_minimum_required(VERSION 3.18)
project(deli_core LANGUAGES CXX)

# The extracted core uses GEOS C++ headers and library only.
# For a non-system installation pass -DCMAKE_PREFIX_PATH=/path/to/geos.
find_path(DELI_GEOS_INCLUDE_DIR NAMES geos/geom/Geometry.h REQUIRED)
find_library(DELI_GEOS_LIBRARY NAMES geos REQUIRED)
include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(DELI_GEOS DEFAULT_MSG
    DELI_GEOS_INCLUDE_DIR DELI_GEOS_LIBRARY)

add_library(deli_core INTERFACE)
target_compile_features(deli_core INTERFACE cxx_std_14)
target_include_directories(deli_core INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include ${DELI_GEOS_INCLUDE_DIR})
target_link_libraries(deli_core INTERFACE ${DELI_GEOS_LIBRARY})

add_executable(deli_example examples/core_example.cpp)
target_link_libraries(deli_example PRIVATE deli_core)

add_executable(deli_bench tools/deli_bench.cpp)
target_link_libraries(deli_bench PRIVATE deli_core)

add_executable(deli_characterize tools/deli_characterize.cpp)
target_link_libraries(deli_characterize PRIVATE deli_core)

include(CTest)
if(BUILD_TESTING)
    add_executable(deli_core_tests tests/core_test.cpp)
    target_link_libraries(deli_core_tests PRIVATE deli_core)
    add_test(NAME deli_core_correctness COMMAND deli_core_tests)
    add_executable(deli_directory_regression tests/directory_regression.cpp)
    target_link_libraries(deli_directory_regression PRIVATE deli_core)
    add_test(NAME deli_directory_regression COMMAND deli_directory_regression)
    add_test(NAME deli_example COMMAND deli_example)
    add_executable(deli_evaluation_tests tests/evaluation_test.cpp)
    target_include_directories(deli_evaluation_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tools)
    target_link_libraries(deli_evaluation_tests PRIVATE deli_core)
    add_test(NAME deli_evaluation COMMAND deli_evaluation_tests
        ${CMAKE_CURRENT_BINARY_DIR}/evaluation_fixture)
    add_test(NAME deli_cli_help COMMAND deli_bench --help)
    add_test(NAME deli_cli_integration COMMAND ${CMAKE_COMMAND}
        -DBENCH=$<TARGET_FILE:deli_bench>
        -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/input
        -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/cli_results
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_test.cmake)
    # Python is optional: the core and evaluator remain C++-only.
    find_package(Python3 3.8 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME deli_data_tools COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/data_tools_test.py
            --bench $<TARGET_FILE:deli_bench>
            --characterize $<TARGET_FILE:deli_characterize>)
    endif()
endif()

# Query generation is optional; normal C++ builds need neither Java nor Maven.
option(DELI_TEST_JAVA_GENERATOR "Test optional JTS Java query-generation pipeline" OFF)
if(BUILD_TESTING AND DELI_TEST_JAVA_GENERATOR)
    find_package(Java 11 REQUIRED COMPONENTS Development Runtime)
    set(DELI_JTS_JAR "" CACHE FILEPATH "Path to jts-core-1.20.0.jar")
    if(NOT EXISTS "${DELI_JTS_JAR}")
        message(FATAL_ERROR "Set DELI_JTS_JAR to an installed jts-core-1.20.0.jar")
    endif()
    add_test(NAME deli_java_query_pipeline COMMAND ${CMAKE_COMMAND}
        -DJAVA=${Java_JAVA_EXECUTABLE}
        -DJAVAC=${Java_JAVAC_EXECUTABLE}
        -DJTS_JAR=${DELI_JTS_JAR}
        -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/java/jts-query-generator/src/main/java/org/glin/repro/JtsKnnQueryGenerator.java
        -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/examples/input/generator_objects.wkt
        -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/java_pipeline
        -DBENCH=$<TARGET_FILE:deli_bench>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/java_pipeline_test.cmake)
    if(Python3_Interpreter_FOUND)
        add_test(NAME deli_data_tools_java COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/data_tools_test.py
            --bench $<TARGET_FILE:deli_bench>
            --java ${Java_JAVA_EXECUTABLE} --javac ${Java_JAVAC_EXECUTABLE}
            --jts ${DELI_JTS_JAR}
            DataToolsTest.test_public_java_calibration_pipeline)
    endif()
endif()
