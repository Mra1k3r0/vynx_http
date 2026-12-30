cmake_minimum_required(VERSION 3.16)

project(vynx_http
    VERSION 0.1.0
    DESCRIPTION "High-performance C++ HTTP client"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Build options
option(VYNX_HTTP_BUILD_TESTS "Build tests" ON)
option(VYNX_HTTP_BUILD_EXAMPLES "Build examples" ON)

# Keep strict warnings local to this project so GoogleTest uses its own flags.
if(MSVC)
    set(VYNX_HTTP_WARNINGS /W4 /WX)
else()
    set(VYNX_HTTP_WARNINGS -Wall -Wextra -Wpedantic -Werror)
endif()

# Include directories
include_directories(${CMAKE_SOURCE_DIR}/include)

# Add subdirectories
add_subdirectory(src)
target_compile_options(vynx_http PRIVATE ${VYNX_HTTP_WARNINGS})

if(VYNX_HTTP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    target_compile_options(vynx_http_tests PRIVATE ${VYNX_HTTP_WARNINGS})
endif()

if(VYNX_HTTP_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
