cmake_minimum_required(VERSION 3.24)
project(kb_process_memory LANGUAGES CXX)

# Stand-alone consumer of the installed KernBridge SDK. Configure with
# -DCMAKE_PREFIX_PATH=<KernBridge install prefix>; no add_subdirectory needed.
find_package(KernBridge CONFIG REQUIRED)

add_library(process_memory_core STATIC
    src/process_memory.cpp
    src/sdk_memory_access.cpp)
target_include_directories(process_memory_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(process_memory_core PUBLIC KernBridge::Client)
target_compile_features(process_memory_core PUBLIC cxx_std_17)

add_executable(kb_process_memory src/main.cpp)
target_link_libraries(kb_process_memory PRIVATE process_memory_core)
target_compile_features(kb_process_memory PRIVATE cxx_std_17)

if(MSVC)
    target_compile_options(process_memory_core PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(kb_process_memory PRIVATE /W4 /permissive- /utf-8)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(process_memory_tests tests/process_memory_tests.cpp)
    target_link_libraries(process_memory_tests PRIVATE process_memory_core)
    target_compile_features(process_memory_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(process_memory_tests PRIVATE /W4 /permissive- /utf-8)
    endif()
    add_test(NAME process_memory_tests COMMAND process_memory_tests)
endif()
