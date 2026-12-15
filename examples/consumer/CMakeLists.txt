cmake_minimum_required(VERSION 3.24)
project(kb_consumer LANGUAGES CXX)

# This is a stand-alone project: it intentionally has no add_subdirectory()
# relationship with KernBridge. It consumes only the installed SDK, exactly
# like d7-lab / ScyllaDumper would.
find_package(KernBridge CONFIG REQUIRED)

add_executable(kb_consumer main.cpp)
target_link_libraries(kb_consumer PRIVATE KernBridge::Client KernBridge::Loader)
target_compile_features(kb_consumer PRIVATE cxx_std_17)
