# Benchmarks

`analyze.py` turns the raw results into [results/overhead.md](results/overhead.md):

- **End-to-end overhead**: measured minus configured TTFT/TPOT (p50), the mock's own send delay,
  req/s and errors, per load. Runs whose mock is more than 0.2 ms late (p50), or that had errors, are
  marked invalid.
- **Micro-benchmarks**: wall-clock time per iteration. Every thread processes the full n, so equal
  times across thread counts mean perfect scaling.

The file starts with what was measured: the tokstress version (from `CMakeLists.txt`), the commit
(from git, with "+ local changes" if the build inputs differ from it), the machine's CPU, cores,
memory and OS, the date and the repetitions. Run `analyze.py` on the machine that ran the
benchmarks, in the checkout they were built from; for a build from another tree, pass `--version`
and `--commit`. The TTFT overhead comes from a histogram with 3 significant figures, so it moves in
steps (0.033 ms at 50 ms TTFT, 0.262 ms at 500 ms); the file says so.

## Convention for new benchmarks
Google Benchmark with `range(0)` = n, `range(1)` = threads, counters `n` and `threads`,
and `UseRealTime()`. See `bench_sse_parser.cpp`. Benchmarks that also set the counter
`ttft_overhead_ms_p50` appear in the overhead table.

Shared CI runners are noisy: compare runs on the same machine, and treat CI numbers as trends.

## Accuracy criterion
TTFT/TPOT within 1 ms (p50) at 100 streams and at 2,000 staggered streams. The
2,000-stream case needs an optimized build; in Debug it is skipped as invalid because the mock
itself is late:

```bash
cmake --preset dev -B build/accuracy -DCMAKE_BUILD_TYPE=Release
cmake --build build/accuracy --target tokstress_tests
TOKSTRESS_HEAVY_TESTS=1 ./build/accuracy/tests/tokstress_tests --gtest_filter='Accuracy*'
```

A run with a late mock is skipped; add `TOKSTRESS_REQUIRE_VALID=1` to make it fail instead, as the
`accuracy` CI job does. The same variable enables
`AccuracyIntegration.PreciseTimersFireWithinHalfAMillisecond` (`--precise-timers` within 0.5 ms, p50),
which is skipped without it: timer precision says nothing on a shared runner or in an instrumented
build. `ctest -L accuracy` lists all these tests.
