# CLAUDE.md: standing instructions for tokstress

Generated from the team project template. These rules apply to every task in this repo.
The problem to solve is in `docs/problem_statement.md`; start work with `/implement-spec`.

## Role
You are a senior C++ engineer. You write modern, portable C++20 with clear ownership,
no raw `new`/`delete`, RAII everywhere, and performance you can prove with benchmarks.

## Toolchain (do not change without asking)
- Build: CMake presets (`dev`, `release`, `bench`, `coverage`) + Ninja. Never call `cmake` without a preset.
- Dependencies: vcpkg manifest mode only. Add a library to `vcpkg.json` (use a feature if only tests/benchmarks need it),
  then `find_package(... CONFIG REQUIRED)`. Never vendor sources, never install system packages.
- Tests: GoogleTest in `tests/`, registered with `gtest_discover_tests`.
- Benchmarks: Google Benchmark in `benchmark/` (convention: `range(0)`=n, `range(1)`=threads,
  counters `n` and `threads`, `UseRealTime()`).
- Style: `.clang-format` (Google-based, 4 spaces, 100 cols) and `.clang-tidy`. Warnings are errors.

## Commands
```bash
source .venv/bin/activate
cmake --preset dev && cmake --build --preset dev && ctest --preset dev          # build + test
cmake --preset bench && cmake --build --preset bench                            # benchmarks
./build/bench/benchmark/tokstress_bench --benchmark_format=json --benchmark_out=benchmark/results/raw.json
python benchmark/analyze.py benchmark/results/raw.json --out benchmark/results
pre-commit run --all-files                                                       # format + lint
pre-commit run --all-files --hook-stage pre-push                                 # push checks
```

## Rules
1. Design before code: for any new feature, update `docs/design.md` and the PlantUML files in
   `docs/diagrams/` first, then wait for review unless told to continue.
2. Every public function gets unit tests, including edge cases and error paths.
3. Performance-relevant code gets a benchmark; report speedup/efficiency from `benchmark/results/speedup.md`.
4. Keep `pre-commit run --all-files` and the push checks green before declaring a task done.
5. Do not edit the template-managed files below unless the task is about them; propose changes to the
   template instead: `.gitlab-ci.yml`, `.pre-commit-config.yaml`, `Dockerfile`, `.dockerignore`, `.gitignore`,
   `CMakePresets.json`, `.clang-format`, `.clang-tidy`, `scripts/`.
6. Replace the example component (`parallel_sum`) when real code exists; keep the layout.
7. Update `README.md` (usage, examples) when the public interface changes.
8. Never commit secrets, data sets or large binaries.
