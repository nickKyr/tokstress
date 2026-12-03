# Benchmark results

## End-to-end overhead

Measured minus configured TTFT/TPOT (p50, ms) against the in-process mock. *Mock delay* is how late the mock itself sent first tokens (p50, ms).
Criterion: both overheads within 1 ms; a run is valid only with a mock delay of at most 0.2 ms and no errors.

Median [min, max] of 3 repetitions; errors are the worst one.

| load | streams | workers | TTFT overhead | TPOT overhead | mock delay | req/s | errors | criterion |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| BM_E2eOverhead | 100 | 4 | 0.135 [0.135, 0.168] | 0.068 [0.068, 0.068] | 0.036 [0.036, 0.036] | 1,136 | 0 | met |
| BM_E2eOverhead | 100 | 8 | 0.168 [0.168, 0.168] | 0.068 [0.068, 0.068] | 0.036 [0.035, 0.036] | 1,135 | 0 | met |
| BM_E2eOverhead | 1,000 | 4 | 0.463 [0.397, 0.561] | 0.330 [0.297, 0.412] | 0.263 [0.249, 0.353] | 10,762 | 0 | trend |
| BM_E2eOverhead | 1,000 | 8 | 0.430 [0.364, 0.758] | 0.314 [0.273, 0.543] | 0.260 [0.215, 0.419] | 10,878 | 0 | trend |
| BM_E2eOverhead | 2,000 | 4 | 8.262 [7.967, 10.457] | 5.753 [5.524, 7.285] | 4.501 [4.437, 5.256] | 16,472 | 0 | trend |
| BM_E2eOverhead | 2,000 | 8 | 8.786 [7.967, 8.950] | 6.114 [5.671, 6.122] | 4.116 [3.915, 4.488] | 15,966 | 104 | trend |
| BM_E2eOverheadPaced | 2,000 | 4 | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.070] | 0.040 [0.039, 0.040] | 2,825 | 0 | met |
| BM_E2eOverheadPaced | 2,000 | 8 | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.070] | 0.039 [0.038, 0.040] | 2,808 | 0 | met |

## Micro-benchmarks

Every thread processes the full n: equal times across threads mean perfect scaling.

| benchmark | n | threads | time [ms] |
|---|---:|---:|---:|
| BM_ChunkDecodeNlohmann | 1,024 | 1 | 1.529 |
| BM_ChunkDecodeNlohmann | 1,024 | 2 | 3.293 |
| BM_ChunkDecodeNlohmann | 1,024 | 4 | 1.926 |
| BM_ChunkDecodeNlohmann | 1,024 | 8 | 4.220 |
| BM_ChunkDecodeNlohmann | 16,384 | 1 | 25.007 |
| BM_ChunkDecodeNlohmann | 16,384 | 2 | 52.573 |
| BM_ChunkDecodeNlohmann | 16,384 | 4 | 29.675 |
| BM_ChunkDecodeNlohmann | 16,384 | 8 | 57.145 |
| BM_ChunkDecodeSimdjson | 1,024 | 1 | 0.120 |
| BM_ChunkDecodeSimdjson | 1,024 | 2 | 0.135 |
| BM_ChunkDecodeSimdjson | 1,024 | 4 | 0.145 |
| BM_ChunkDecodeSimdjson | 1,024 | 8 | 0.260 |
| BM_ChunkDecodeSimdjson | 16,384 | 1 | 1.605 |
| BM_ChunkDecodeSimdjson | 16,384 | 2 | 1.840 |
| BM_ChunkDecodeSimdjson | 16,384 | 4 | 1.764 |
| BM_ChunkDecodeSimdjson | 16,384 | 8 | 2.917 |
| BM_HistogramRecord | 16,384 | 1 | 0.155 |
| BM_HistogramRecord | 16,384 | 2 | 0.172 |
| BM_HistogramRecord | 16,384 | 4 | 0.194 |
| BM_HistogramRecord | 16,384 | 8 | 0.353 |
| BM_HistogramRecord | 262,144 | 1 | 2.084 |
| BM_HistogramRecord | 262,144 | 2 | 2.285 |
| BM_HistogramRecord | 262,144 | 4 | 2.811 |
| BM_HistogramRecord | 262,144 | 8 | 3.957 |
| BM_SseParser | 1,024 | 1 | 0.312 |
| BM_SseParser | 1,024 | 2 | 0.336 |
| BM_SseParser | 1,024 | 4 | 0.380 |
| BM_SseParser | 1,024 | 8 | 0.562 |
| BM_SseParser | 65,536 | 1 | 1073.738 |
| BM_SseParser | 65,536 | 2 | 1079.881 |
| BM_SseParser | 65,536 | 4 | 1126.108 |
| BM_SseParser | 65,536 | 8 | 1653.841 |
