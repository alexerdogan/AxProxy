cmake_minimum_required(VERSION 3.16)
project(axproxy_linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(axproxy_core
    src/paths.cpp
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
    src/backend_forwarder.cpp
    src/amp_forwarder.cpp
    src/vercel_forwarder.cpp
    src/http_proxy_server.cpp
    src/provider_catalog.cpp
    src/config_composer.cpp
    src/auth_command_runner.cpp
    src/runtime_context.cpp
    src/cli_commands.cpp
)

target_include_directories(axproxy_core PUBLIC include third_party)
target_compile_options(axproxy_core PRIVATE -Wall -Wextra -Wpedantic)
find_package(CURL REQUIRED)
find_package(yaml-cpp REQUIRED)
target_link_libraries(axproxy_core PUBLIC CURL::libcurl)
# yaml-cpp 0.8+ exports a namespaced target; 0.7 (Ubuntu 22.04) only the plain one.
if(TARGET yaml-cpp::yaml-cpp)
    target_link_libraries(axproxy_core PUBLIC yaml-cpp::yaml-cpp)
else()
    target_link_libraries(axproxy_core PUBLIC yaml-cpp)
endif()

option(ENABLE_SANITIZERS "Enable ASan+UBSan" OFF)
if(ENABLE_SANITIZERS)
    target_compile_options(axproxy_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(axproxy_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(axproxy
    src/main.cpp
)

target_link_libraries(axproxy PRIVATE axproxy_core)

enable_testing()

add_executable(test_config_store tests/test_config_store.cpp)
target_link_libraries(test_config_store PRIVATE axproxy_core)
add_test(NAME test_config_store COMMAND test_config_store)

add_executable(test_auth_store tests/test_auth_store.cpp)
target_link_libraries(test_auth_store PRIVATE axproxy_core)
add_test(NAME test_auth_store COMMAND test_auth_store)

add_executable(test_thinking_proxy_logic tests/test_thinking_proxy_logic.cpp)
target_link_libraries(test_thinking_proxy_logic PRIVATE axproxy_core)
add_test(NAME test_thinking_proxy_logic COMMAND test_thinking_proxy_logic)

add_executable(test_config_composer tests/test_config_composer.cpp)
target_link_libraries(test_config_composer PRIVATE axproxy_core)
add_test(NAME test_config_composer COMMAND test_config_composer)

add_executable(test_config_composer_validation tests/test_config_composer_validation.cpp)
target_link_libraries(test_config_composer_validation PRIVATE axproxy_core)
add_test(NAME test_config_composer_validation COMMAND test_config_composer_validation)

add_executable(test_auth_command_runner tests/test_auth_command_runner.cpp)
target_link_libraries(test_auth_command_runner PRIVATE axproxy_core)
add_test(NAME test_auth_command_runner COMMAND test_auth_command_runner)

add_executable(test_backend_probe tests/test_backend_probe.cpp)
target_link_libraries(test_backend_probe PRIVATE axproxy_core)
add_test(NAME test_backend_probe COMMAND test_backend_probe)

add_executable(test_http_and_utils tests/test_http_and_utils.cpp)
target_link_libraries(test_http_and_utils PRIVATE axproxy_core)
add_test(NAME test_http_and_utils COMMAND test_http_and_utils)

add_executable(test_all_runner tests/test_all_runner.cpp)
add_dependencies(test_all_runner
    test_config_store
    test_auth_store
    test_thinking_proxy_logic
    test_config_composer
    test_config_composer_validation
    test_auth_command_runner
    test_backend_probe
    test_http_and_utils
)
add_test(NAME test_all_runner COMMAND test_all_runner)
set_tests_properties(test_all_runner PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

add_test(NAME test_cli_smoke COMMAND ${CMAKE_SOURCE_DIR}/tests/test_cli_smoke.sh)
set_tests_properties(test_cli_smoke PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR} ENVIRONMENT "AXPROXY_BIN=./axproxy")
