cmake_minimum_required(VERSION 3.16)
project(axproxy_linux VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(AXPROXY_VERSION "${PROJECT_VERSION}" CACHE STRING "Version reported by axproxy --version")
option(AXPROXY_WERROR "Treat compiler warnings as errors" OFF)
option(ENABLE_SANITIZERS "Enable ASan+UBSan" OFF)

add_compile_options(-Wall -Wextra -Wpedantic)
if(AXPROXY_WERROR)
    add_compile_options(-Werror)
endif()
if(ENABLE_SANITIZERS)
    # Fatal UBSan reports, so a test that triggers undefined behavior fails.
    add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(yaml-cpp REQUIRED)

add_library(axproxy_core STATIC
    src/paths.cpp
    src/logger.cpp
    src/pid_file.cpp
    src/process_manager.cpp
    src/config_store.cpp
    src/auth_store.cpp
    src/daemon.cpp
    src/backend_probe.cpp
    src/model_alias_mapper.cpp
    src/thinking_transformer.cpp
    src/thinking_proxy_logic.cpp
    src/http_utils.cpp
    src/http_request_parser.cpp
    src/curl_relay.cpp
    src/backend_forwarder.cpp
    src/amp_forwarder.cpp
    src/vercel_forwarder.cpp
    src/http_proxy_server.cpp
    src/proxy_settings.cpp
    src/provider_catalog.cpp
    src/config_composer.cpp
    src/auth_command_runner.cpp
    src/runtime_context.cpp
    src/cli_commands.cpp
)

target_include_directories(axproxy_core PUBLIC include)
target_include_directories(axproxy_core SYSTEM PUBLIC third_party)
target_compile_definitions(axproxy_core PUBLIC "AXPROXY_VERSION_STRING=\"${AXPROXY_VERSION}\"")
target_link_libraries(axproxy_core PUBLIC CURL::libcurl Threads::Threads)
# yaml-cpp 0.8+ exports a namespaced target; 0.7 (Ubuntu 22.04) only the plain one.
if(TARGET yaml-cpp::yaml-cpp)
    target_link_libraries(axproxy_core PUBLIC yaml-cpp::yaml-cpp)
else()
    target_link_libraries(axproxy_core PUBLIC yaml-cpp)
endif()

add_executable(axproxy src/main.cpp)
target_link_libraries(axproxy PRIVATE axproxy_core)

enable_testing()

set(AXPROXY_UNIT_TESTS
    test_config_store
    test_auth_store
    test_thinking_proxy_logic
    test_config_composer
    test_config_composer_validation
    test_auth_command_runner
    test_backend_probe
    test_http_and_utils
    test_process_and_pid_file
    test_proxy_server
)

foreach(test_name IN LISTS AXPROXY_UNIT_TESTS)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE axproxy_core)
    add_test(NAME ${test_name} COMMAND ${test_name})
    # Each test also points HOME at its own temporary directory; this is a
    # second guard so no test can touch the real ~/.config/axproxy.
    set_tests_properties(${test_name} PROPERTIES
        ENVIRONMENT "HOME=${CMAKE_BINARY_DIR}/test-home/${test_name}"
        TIMEOUT 120)
endforeach()

string(REPLACE ";" "," AXPROXY_UNIT_TESTS_CSV "${AXPROXY_UNIT_TESTS}")
add_executable(test_all_runner tests/test_all_runner.cpp)
target_compile_definitions(test_all_runner PRIVATE "AXPROXY_UNIT_TESTS=\"${AXPROXY_UNIT_TESTS_CSV}\"")
add_dependencies(test_all_runner ${AXPROXY_UNIT_TESTS})
add_test(NAME test_all_runner COMMAND test_all_runner)
set_tests_properties(test_all_runner PROPERTIES
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    ENVIRONMENT "HOME=${CMAKE_BINARY_DIR}/test-home/test_all_runner"
    TIMEOUT 300)

add_test(NAME test_cli_smoke COMMAND bash ${CMAKE_SOURCE_DIR}/tests/test_cli_smoke.sh $<TARGET_FILE:axproxy>)
set_tests_properties(test_cli_smoke PROPERTIES
    ENVIRONMENT "HOME=${CMAKE_BINARY_DIR}/test-home/test_cli_smoke"
    TIMEOUT 120)

add_test(NAME test_daemon_integration
    COMMAND bash ${CMAKE_SOURCE_DIR}/tests/test_daemon_integration.sh $<TARGET_FILE:axproxy> ${CMAKE_SOURCE_DIR}/tests/fake_backend.py)
set_tests_properties(test_daemon_integration PROPERTIES
    ENVIRONMENT "HOME=${CMAKE_BINARY_DIR}/test-home/test_daemon_integration"
    TIMEOUT 300)
