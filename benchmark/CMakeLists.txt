find_package(benchmark CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(simdjson CONFIG REQUIRED)

add_executable(tokstress_bench bench_sse_parser.cpp bench_chunk_decode.cpp
                               bench_histogram.cpp bench_e2e_overhead.cpp)
set_target_properties(tokstress_bench PROPERTIES OUTPUT_NAME tokstress_bench)
target_link_libraries(
  tokstress_bench
  PRIVATE tokstress::tokstress tokstress::mock benchmark::benchmark_main
          nlohmann_json::nlohmann_json simdjson::simdjson project_warnings)
