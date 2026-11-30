cmake_minimum_required(VERSION 3.18)
project(BikeStation VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BS_ENABLE_WARNINGS "Enable extra compiler warnings" ON)

find_path(JSONC_INCLUDE_DIR NAMES json-c/json.h REQUIRED)
find_library(JSONC_LIBRARY NAMES json-c REQUIRED)
find_package(Threads REQUIRED)

if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
    # Resolve only against the QNX target sysroot; never link host Linux libraries.
    find_path(CURL_INCLUDE_DIR NAMES curl/curl.h REQUIRED)
    find_library(CURL_LIBRARY NAMES curl REQUIRED)
    set(BS_CURL_LINK ${CURL_LIBRARY})
    set(BS_CURL_INCLUDE ${CURL_INCLUDE_DIR})
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CURL_PC REQUIRED IMPORTED_TARGET libcurl)
    set(BS_CURL_LINK PkgConfig::CURL_PC)
endif()

add_library(bs_common STATIC
    src/common/common.cpp
    src/common/shared_json.cpp
    src/common/ipc.cpp
)
target_include_directories(bs_common PUBLIC src/common ${JSONC_INCLUDE_DIR})
target_link_libraries(bs_common PUBLIC ${JSONC_LIBRARY} Threads::Threads)

if(BS_ENABLE_WARNINGS)
    if(MSVC)
        target_compile_options(bs_common PRIVATE /W4)
    else()
        target_compile_options(bs_common PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

add_executable(gbfs_ingest src/gbfs_ingest/main.cpp)
target_include_directories(gbfs_ingest PRIVATE ${BS_CURL_INCLUDE})
target_link_libraries(gbfs_ingest PRIVATE bs_common ${BS_CURL_LINK})

add_executable(surge_opt_engine src/surge_opt_engine/main.cpp)
target_link_libraries(surge_opt_engine PRIVATE bs_common)

add_executable(smart_dock_sim src/smart_dock_sim/main.cpp)
target_link_libraries(smart_dock_sim PRIVATE bs_common Threads::Threads)

add_executable(bike_station_ui src/bike_station_ui/main.cpp)
target_link_libraries(bike_station_ui PRIVATE bs_common Threads::Threads)
target_compile_definitions(bike_station_ui PRIVATE BS_FRONTEND_DIR="${CMAKE_CURRENT_SOURCE_DIR}/frontend")

if(BS_ENABLE_WARNINGS AND NOT MSVC)
    foreach(target gbfs_ingest surge_opt_engine smart_dock_sim bike_station_ui)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endforeach()
endif()

install(TARGETS gbfs_ingest surge_opt_engine smart_dock_sim bike_station_ui RUNTIME DESTINATION bin)
install(DIRECTORY frontend/ DESTINATION share/bike-station/frontend)
install(DIRECTORY data/ DESTINATION share/bike-station/data)

include(CTest)
if(BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND AND NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
        add_test(NAME gbfs_adapter_contracts
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_gbfs_adapters.py)
        set_tests_properties(gbfs_adapter_contracts PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
        add_test(NAME history_analytics_contracts
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_history_analytics.py)
        set_tests_properties(history_analytics_contracts PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} RUN_SERIAL TRUE)
        if(NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
            execute_process(COMMAND ${Python3_EXECUTABLE} -c "import numpy, sklearn" RESULT_VARIABLE BS_ML_TEST_DEPS)
            if(BS_ML_TEST_DEPS EQUAL 0)
                add_test(NAME ridership_model_contracts
                    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ridership_pipeline.py)
                set_tests_properties(ridership_model_contracts PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} RUN_SERIAL TRUE)
            else()
                message(STATUS "Optional ML Python packages not installed; ridership model contract test is available via requirements-ml.txt")
            endif()
        endif()
    endif()
endif()
