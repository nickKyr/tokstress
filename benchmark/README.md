# Benchmarks

Every benchmark reports wall-clock time for a problem size `n` and a number of workers `p`.
`analyze.py` turns the raw results into:

- **Speedup** S(p) = T(1) / T(p): how many times faster than one worker.
- **Efficiency** E(p) = S(p) / p: how well each extra worker is used (1.0 = perfect scaling).

Results: [results/speedup.md](results/speedup.md) and `results/speedup.png`.

## Convention for new benchmarks
Google Benchmark with `range(0)` = n, `range(1)` = threads, counters `n` and `threads`,
and `UseRealTime()`. See `bench_sse_parser.cpp`.

Shared CI runners are noisy: compare runs on the same machine, and treat CI numbers as trends.
