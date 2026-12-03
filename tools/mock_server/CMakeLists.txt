# tokstress_mock: an OpenAI-compatible SSE mock server, built as a library so
# integration tests can embed it in-process (no port races, exact knowledge of
# its own configured delays - see docs/design.md 2.10). tokstress_mock_server is
# the standalone CLI for manual testing. It links tokstress::tokstress to reuse
# Duration/TimePoint (tokstress/time.hpp) and asio - it does not use any of the
# client/engine functionality, only those shared low-level types.
find_package(nlohmann_json CONFIG REQUIRED)

add_library(tokstress_mock src/mock_server.cpp)
add_library(tokstress::mock ALIAS tokstress_mock)
target_include_directories(
  tokstress_mock PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(
  tokstress_mock
  PUBLIC tokstress::tokstress
  PRIVATE nlohmann_json::nlohmann_json project_warnings)

find_package(CLI11 CONFIG REQUIRED)
add_executable(tokstress_mock_server src/main.cpp)
target_link_libraries(tokstress_mock_server
                      PRIVATE tokstress::mock CLI11::CLI11 project_warnings)
