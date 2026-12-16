cmake_minimum_required(VERSION 3.25)

# Wheel builds (scikit-build-core, see pyproject.toml) run CMake without a
# preset: take vcpkg's toolchain from VCPKG_ROOT as the presets do, and offer
# the wheel triplets in packaging/.
if(SKBUILD)
  if(NOT DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED ENV{VCPKG_ROOT})
    set(CMAKE_TOOLCHAIN_FILE
        "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
        CACHE FILEPATH "vcpkg toolchain")
  endif()
  list(APPEND VCPKG_OVERLAY_TRIPLETS
       "${CMAKE_CURRENT_SOURCE_DIR}/packaging/vcpkg-triplets")
endif()

# The one place for the version: pyproject.toml reads it from here, and
# `tokstress --version` prints it.
project(
  tokstress
  VERSION 0.5.2
  DESCRIPTION "Load tester for LLM inference servers"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(BUILD_TESTING "Build unit tests (needs vcpkg feature 'tests')" OFF)
option(BUILD_BENCHMARKS "Build benchmarks (needs vcpkg feature 'benchmarks')"
       OFF)
option(ENABLE_COVERAGE "Instrument for coverage (GCC/Clang)" OFF)
option(WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

# ---------------------------------------------------------------- warnings
add_library(project_warnings INTERFACE)
if(MSVC)
  target_compile_options(project_warnings INTERFACE /W4 /permissive-)
  if(WARNINGS_AS_ERRORS)
    target_compile_options(project_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(
    project_warnings
    INTERFACE -Wall
              -Wextra
              -Wpedantic
              -Wshadow
              -Wconversion
              -Wsign-conversion
              -Wnon-virtual-dtor
              -Wold-style-cast)
  if(WARNINGS_AS_ERRORS)
    target_compile_options(project_warnings INTERFACE -Werror)
  endif()
endif()

if(ENABLE_COVERAGE)
  add_compile_options(--coverage -fprofile-update=atomic -O0 -g)
  add_link_options(--coverage)
endif()

find_package(Threads REQUIRED)
find_package(asio CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(simdjson CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(hdr_histogram CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)

# ---------------------------------------------------------------- library
add_library(
  tokstress
  src/config.cpp
  src/cli.cpp
  src/net/http_request.cpp
  src/net/chunked_decoder.cpp
  src/net/retry_after.cpp
  src/net/http1_client.cpp
  src/net/address_book.cpp
  src/net/connect_limiter.cpp
  src/net/connection_pool.cpp
  src/workload/synthetic_workload.cpp
  src/workload/jsonl_replay_workload.cpp
  src/workload/shared_prefix_workload.cpp
  src/backend/openai_chat_adapter.cpp
  src/backend/openai_completions_adapter.cpp
  src/stats/aggregator.cpp
  src/stats/log_bins.cpp
  src/engine/thread_affinity.cpp
  src/engine/request_preparer.cpp
  src/engine/prompt_memory.cpp
  src/engine/stream_dumper.cpp
  src/engine/worker.cpp
  src/engine/engine.cpp
  src/engine/sweep_runner.cpp
  src/report/stdout_table_reporter.cpp
  src/report/json_summary_reporter.cpp
  src/report/jsonl_raw_reporter.cpp
  src/report/csv_reporter.cpp
  src/report/progress_reporter.cpp
  src/report/run_reporter.cpp
  src/report/failure_hint.cpp
  src/report/sweep_report.cpp
  src/report/report_data.cpp
  src/report/html_page.cpp
  src/report/html_reporter.cpp
  src/report/report_command.cpp)
add_library(tokstress::tokstress ALIAS tokstress)

# The HTML report's page: template, styles and script are ordinary files,
# embedded at build time.
set(TOKSTRESS_HTML_ASSETS template.html report.css charts.js report.js)
set(TOKSTRESS_HTML_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/report/html)
set(TOKSTRESS_HTML_HEADER
    ${CMAKE_CURRENT_BINARY_DIR}/generated/tokstress/html_assets.hpp)
list(TRANSFORM TOKSTRESS_HTML_ASSETS
     PREPEND ${TOKSTRESS_HTML_DIR}/ OUTPUT_VARIABLE tokstress_html_files)
list(JOIN TOKSTRESS_HTML_ASSETS "|" tokstress_html_list)
add_custom_command(
  OUTPUT ${TOKSTRESS_HTML_HEADER}
  COMMAND
    ${CMAKE_COMMAND} -DOUTPUT=${TOKSTRESS_HTML_HEADER}
    -DINPUT_DIR=${TOKSTRESS_HTML_DIR} -DFILES=${tokstress_html_list}
    -DNAMESPACE=tokstress::report::html_assets -P
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_files.cmake
  DEPENDS ${tokstress_html_files}
          ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_files.cmake
  COMMENT "Embedding the HTML report's page"
  VERBATIM)
target_sources(tokstress PRIVATE ${TOKSTRESS_HTML_HEADER})
target_include_directories(tokstress
                           PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(
  tokstress PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
                   $<INSTALL_INTERFACE:include>)
target_compile_definitions(tokstress PUBLIC ASIO_STANDALONE)
target_link_libraries(
  tokstress
  PUBLIC
    Threads::Threads
    asio::asio
    OpenSSL::SSL
    OpenSSL::Crypto
    $<IF:$<TARGET_EXISTS:hdr_histogram::hdr_histogram>,hdr_histogram::hdr_histogram,hdr_histogram::hdr_histogram_static>
  PRIVATE simdjson::simdjson nlohmann_json::nlohmann_json CLI11::CLI11 fmt::fmt
          project_warnings)
# The one place for the version: pyproject.toml reads it from project(), and
# `tokstress --version` and written config files print it.
target_compile_definitions(tokstress
                           PRIVATE TOKSTRESS_VERSION="${PROJECT_VERSION}")

# ---------------------------------------------------------------- CLI
add_executable(tokstress_cli src/main.cpp)
set_target_properties(tokstress_cli PROPERTIES OUTPUT_NAME tokstress)
target_link_libraries(tokstress_cli PRIVATE tokstress project_warnings)

if(SKBUILD)
  # The wheel holds only the executable, as a script, so that pip puts it on
  # PATH.
  install(TARGETS tokstress_cli RUNTIME DESTINATION "${SKBUILD_SCRIPTS_DIR}"
                                        COMPONENT cli)
else()
  install(TARGETS tokstress_cli RUNTIME DESTINATION bin COMPONENT cli)
endif()

# ---------------------------------------------------------------- mock server
# (tests/benchmarks)
add_subdirectory(tools/mock_server)

# ---------------------------------------------------------------- tests /
# benchmarks
if(BUILD_TESTING)
  enable_testing()
  add_subdirectory(tests)
endif()

if(BUILD_BENCHMARKS)
  add_subdirectory(benchmark)
endif()
