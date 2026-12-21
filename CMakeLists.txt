cmake_minimum_required(VERSION 3.24)
project(KernBridge VERSION 0.2.0 LANGUAGES CXX)

include(CTest)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Keep generated sources beside the CMake build tree. The default layout is
# build/ninja-x64 plus build/generated; callers may override this for custom
# build orchestration.
set(KB_EMBEDDED_SOURCE
    "${CMAKE_SOURCE_DIR}/build/generated/embedded_images.cpp"
    CACHE FILEPATH "Generated embedded driver/loader source")
get_filename_component(KB_EMBEDDED_SOURCE "${KB_EMBEDDED_SOURCE}" ABSOLUTE)
option(KB_REQUIRE_EMBEDDED_IMAGES
    "Fail configuration when generated driver/loader images are unavailable" OFF)
set(KB_EMBEDDED_AVAILABLE OFF)
if(EXISTS "${KB_EMBEDDED_SOURCE}")
    set(KB_EMBEDDED_AVAILABLE ON)
else()
    if(KB_REQUIRE_EMBEDDED_IMAGES)
        message(FATAL_ERROR
            "Missing generated embedded source: ${KB_EMBEDDED_SOURCE}. "
            "Run tools\\build\\build_drivers.bat first.")
    endif()
    message(STATUS
        "Embedded images are unavailable; using source-only loader stubs. "
        "Live embedded loading requires generated images.")
    set(KB_EMBEDDED_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/loader/embedded_stub.cpp")
endif()

# Kernel driver + static core lib are built by tools/build/*.bat (WDK).
# CMake builds only the user-mode SDK, loader facades, tools and tests.

add_library(kernbridge_protocol INTERFACE)
set_target_properties(kernbridge_protocol PROPERTIES EXPORT_NAME Protocol)
add_library(KernBridge::Protocol ALIAS kernbridge_protocol)
target_include_directories(kernbridge_protocol INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

add_library(kernbridge_client STATIC
    client/client.cpp
    client/cfg.cpp
    client/transport_ioctl.cpp
    client/transport_section.cpp
    client/discovery.cpp)
set_target_properties(kernbridge_client PROPERTIES EXPORT_NAME Client)
add_library(KernBridge::Client ALIAS kernbridge_client)
target_link_libraries(kernbridge_client PUBLIC KernBridge::Protocol)
target_compile_features(kernbridge_client PUBLIC cxx_std_17)

add_library(kernbridge_loader STATIC
    loader/loader.cpp
    loader/embedded.cpp
    "${KB_EMBEDDED_SOURCE}")
set_target_properties(kernbridge_loader PROPERTIES EXPORT_NAME Loader)
add_library(KernBridge::Loader ALIAS kernbridge_loader)
# Discovery (object-directory enumeration + Ping probe) lives in the client
# lib; the loader uses it for presence detection and pre-load cleanup.
target_link_libraries(kernbridge_loader PUBLIC KernBridge::Protocol KernBridge::Client)
target_compile_features(kernbridge_loader PUBLIC cxx_std_17)

option(KB_BUILD_TOOLS "Build command-line tools" ON)
option(KB_BUILD_TESTS "Build tests" ON)

if(KB_BUILD_TOOLS)
    add_executable(kernbridgectl tools/kernbridgectl/main.cpp)
    target_link_libraries(kernbridgectl PRIVATE KernBridge::Client)
    target_compile_features(kernbridgectl PRIVATE cxx_std_17)

    add_executable(kernbridgeload tools/kernbridgeload/main.cpp)
    target_link_libraries(kernbridgeload PRIVATE KernBridge::Loader)
    target_compile_features(kernbridgeload PRIVATE cxx_std_17)

    # Standalone live E2E: loads a real driver and drives a real target process.
    # Not registered with ctest -- it needs elevation, a signed/loaded driver and
    # a working target machine. Run it by hand (see docs/LIVE-E2E.md).
    add_executable(kblive tools/kblive/main.cpp)
    target_link_libraries(kblive PRIVATE KernBridge::Client KernBridge::Loader psapi)
    target_compile_features(kblive PRIVATE cxx_std_17)

    # Lifecycle stress (live only, not in ctest): repeated load, concurrent
    # Stop, DriverUnload vs Stop, rapid reload. Requires elevation + driver.
    add_executable(kbstress tools/kbstress/main.cpp)
    target_link_libraries(kbstress PRIVATE KernBridge::Client KernBridge::Loader)
    target_compile_features(kbstress PRIVATE cxx_std_17)
endif()

if(KB_BUILD_TESTS AND BUILD_TESTING)
    enable_testing()
    set(KB_TESTS
        protocol_test
        test_protocol_layout
        test_header_contract
        test_transport_mock
        test_loader_state
        test_client_embedding
        test_dispatch_validation
        test_write_payload
        test_dispatch_execute
        test_unrestricted)
    foreach(t ${KB_TESTS})
        add_executable(${t} tests/${t}.cpp)
        # test_dispatch_execute compiles the real kernel/src/dispatch.c behind
        # a user-mode ntifs.h shim; the shim dir must precede the SDK include.
        if(t STREQUAL "test_dispatch_execute")
            target_include_directories(${t} PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/shim
                ${CMAKE_CURRENT_SOURCE_DIR}/kernel/include)
        endif()
        if(t STREQUAL "test_loader_state")
            target_link_libraries(${t} PRIVATE KernBridge::Loader)
        elseif(t STREQUAL "test_client_embedding" OR t STREQUAL "test_unrestricted")
            target_link_libraries(${t} PRIVATE KernBridge::Client)
        else()
            target_link_libraries(${t} PRIVATE KernBridge::Protocol)
        endif()
        target_compile_features(${t} PRIVATE cxx_std_17)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    # Remaining unit tests link the client facade directly.
    set(KB_CLIENT_TESTS
        test_client_api
        test_primitive_contract
        test_error_propagation
        test_stop_lifecycle
        test_transport_limits
        test_request_guards
        test_section_desync
        test_discovery
        test_module_enum_vad)
    foreach(t ${KB_CLIENT_TESTS})
        add_executable(${t} tests/${t}.cpp)
        target_link_libraries(${t} PRIVATE KernBridge::Client)
        target_compile_features(${t} PRIVATE cxx_std_17)
        add_test(NAME ${t} COMMAND ${t})
    endforeach()

    add_executable(test_loader_compensation tests/test_loader_compensation.cpp)
    target_link_libraries(test_loader_compensation PRIVATE KernBridge::Loader)
    target_compile_features(test_loader_compensation PRIVATE cxx_std_17)
    add_test(NAME test_loader_compensation COMMAND test_loader_compensation)

    if(KB_EMBEDDED_AVAILABLE)
        add_executable(test_embedded_contract tests/test_embedded_contract.cpp)
        target_link_libraries(test_embedded_contract PRIVATE KernBridge::Loader)
        target_compile_features(test_embedded_contract PRIVATE cxx_std_17)
        add_test(NAME test_embedded_contract COMMAND test_embedded_contract)
    endif()

    # e2e-mock: real Section/Event transport + deterministic user-mode worker.
    add_library(kernbridge_e2e_support STATIC
        tests/e2e/fake_section_worker.cpp
        tests/e2e/e2e_suite.cpp)
    target_include_directories(kernbridge_e2e_support PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e)
    target_link_libraries(kernbridge_e2e_support PUBLIC KernBridge::Client)
    target_compile_features(kernbridge_e2e_support PUBLIC cxx_std_17)

    add_executable(kernbridge_e2e tests/e2e/main.cpp)
    target_link_libraries(kernbridge_e2e PRIVATE
        kernbridge_e2e_support KernBridge::Client KernBridge::Loader)
    target_compile_features(kernbridge_e2e PRIVATE cxx_std_17)
    add_test(NAME e2e_mock COMMAND kernbridge_e2e --mode mock --transport section)

    # Stop lifecycle over the real Section worker (threads + events + section),
    # not a flag-flipping fake transport.
    add_executable(test_section_stop_real tests/test_section_stop_real.cpp)
    target_include_directories(test_section_stop_real PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/e2e)
    target_link_libraries(test_section_stop_real PRIVATE
        kernbridge_e2e_support KernBridge::Client)
    target_compile_features(test_section_stop_real PRIVATE cxx_std_17)
    add_test(NAME test_section_stop_real COMMAND test_section_stop_real)

    # A test that cannot run in this environment (e.g. no Global\ object
    # privilege) exits 77. CTest must report SKIP, not FAIL, for those.
    # Kept last so it covers every test registered above.
    get_property(kb_all_tests DIRECTORY PROPERTY TESTS)
    set_tests_properties(${kb_all_tests} PROPERTIES SKIP_RETURN_CODE 77)
endif()

install(TARGETS kernbridge_client kernbridge_loader kernbridge_protocol
    EXPORT KernBridgeTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/$<CONFIG>"
    INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT KernBridgeTargets
    NAMESPACE KernBridge::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KernBridge")

# Config-mode package: find_package(KernBridge CONFIG REQUIRED) needs both the
# Config file and the version file next to the exported targets. Without these
# an external project can only consume the sources via add_subdirectory.
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/KernBridgeConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/KernBridgeConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/KernBridgeConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KernBridge")
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/KernBridgeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/KernBridgeConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/KernBridge")
