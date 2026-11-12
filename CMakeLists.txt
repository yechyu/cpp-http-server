cmake_minimum_required(VERSION 3.16)
project(cpp_http_server LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)

add_compile_options(-Wall -Wextra -Wpedantic)

include_directories(include)

add_executable(http_server
    src/http_parser.cpp
    src/http_response.cpp
    src/router.cpp
    src/static_file.cpp
    src/logger.cpp
    src/server.cpp
    src/main.cpp
)

target_link_libraries(http_server PRIVATE Threads::Threads)

add_executable(http_bench
    bench/http_bench.cpp
)

target_link_libraries(http_bench PRIVATE Threads::Threads)

include(CTest)
if (BUILD_TESTING)
    find_package(Python3 COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND)
        add_test(NAME socket_regressions_poll
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/socket_regressions.py $<TARGET_FILE:http_server>)
        set_tests_properties(socket_regressions_poll PROPERTIES ENVIRONMENT "SERVER_ARGS=--backend poll")
        add_test(NAME socket_regressions_poll_threads
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/socket_regressions.py $<TARGET_FILE:http_server>)
        set_tests_properties(socket_regressions_poll_threads PROPERTIES ENVIRONMENT "SERVER_ARGS=--backend poll --threads 4")
        if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
            add_test(NAME socket_regressions_epoll
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/socket_regressions.py $<TARGET_FILE:http_server>)
            set_tests_properties(socket_regressions_epoll PROPERTIES ENVIRONMENT "SERVER_ARGS=--backend epoll")
            add_test(NAME socket_regressions_epoll_threads
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/socket_regressions.py $<TARGET_FILE:http_server>)
            set_tests_properties(socket_regressions_epoll_threads PROPERTIES ENVIRONMENT "SERVER_ARGS=--backend epoll --threads 4")
        endif()
    endif()
endif()
