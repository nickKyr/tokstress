# Benchmark results

## End-to-end overhead

Measured minus configured TTFT/TPOT (p50, ms) against the in-process mock. *Mock delay* is how late the mock itself sent first tokens (p50, ms).
Criterion: both overheads within 1 ms; a run is valid only with a mock delay of at most 0.2 ms and no errors.

Median [min, max] of 3 repetitions; errors are the worst one.

| load | streams | workers | TTFT overhead | TPOT overhead | mock delay | req/s | errors | criterion |
|---|---:|---:|---:|---:|---:|---:|---:|---|
| BM_E2eOverhead | 100 | 4 | 0.168 [0.135, 0.168] | 0.068 [0.068, 0.068] | 0.036 [0.036, 0.036] | 1,134 | 0 | met |
| BM_E2eOverhead | 100 | 8 | 0.168 [0.135, 0.168] | 0.068 [0.068, 0.068] | 0.037 [0.036, 0.038] | 1,112 | 0 | met |
| BM_E2eOverhead | 1,000 | 4 | 0.397 [0.397, 0.463] | 0.297 [0.273, 0.371] | 0.237 [0.230, 0.287] | 10,852 | 0 | trend |
| BM_E2eOverhead | 1,000 | 8 | 0.594 [0.463, 0.659] | 0.420 [0.322, 0.519] | 0.407 [0.294, 0.442] | 10,700 | 0 | trend |
| BM_E2eOverhead | 2,000 | 4 | 9.900 [9.376, 14.291] | 6.564 [6.490, 10.693] | 5.176 [5.144, 6.846] | 15,930 | 0 | trend |
| BM_E2eOverhead | 2,000 | 8 | 10.490 [10.228, 12.128] | 7.302 [6.974, 7.908] | 5.938 [5.632, 6.291] | 15,244 | 0 | trend |
| BM_E2eOverheadPaced | 2,000 | 4 | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.102] | 0.040 [0.039, 0.041] | 2,792 | 0 | met |
| BM_E2eOverheadPaced | 2,000 | 8 | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.102] | 0.040 [0.039, 0.042] | 2,778 | 0 | met |

## Micro-benchmarks

Every thread processes the full n: equal times across threads mean perfect scaling.

| benchmark | n | threads | time [ms] |
|---|---:|---:|---:|
| BM_ChunkDecodeNlohmann | 1,024 | 1 | 1.560 |
| BM_ChunkDecodeNlohmann | 1,024 | 2 | 3.186 |
| BM_ChunkDecodeNlohmann | 1,024 | 4 | 2.622 |
| BM_ChunkDecodeNlohmann | 1,024 | 8 | 3.980 |
| BM_ChunkDecodeNlohmann | 16,384 | 1 | 24.402 |
| BM_ChunkDecodeNlohmann | 16,384 | 2 | 50.924 |
| BM_ChunkDecodeNlohmann | 16,384 | 4 | 30.567 |
| BM_ChunkDecodeNlohmann | 16,384 | 8 | 61.953 |
| BM_ChunkDecodeSimdjson | 1,024 | 1 | 0.118 |
| BM_ChunkDecodeSimdjson | 1,024 | 2 | 0.128 |
| BM_ChunkDecodeSimdjson | 1,024 | 4 | 0.146 |
| BM_ChunkDecodeSimdjson | 1,024 | 8 | 0.260 |
| BM_ChunkDecodeSimdjson | 16,384 | 1 | 1.555 |
| BM_ChunkDecodeSimdjson | 16,384 | 2 | 1.644 |
| BM_ChunkDecodeSimdjson | 16,384 | 4 | 1.735 |
| BM_ChunkDecodeSimdjson | 16,384 | 8 | 2.902 |
| BM_HistogramRecord | 16,384 | 1 | 0.157 |
| BM_HistogramRecord | 16,384 | 2 | 0.180 |
| BM_HistogramRecord | 16,384 | 4 | 0.197 |
| BM_HistogramRecord | 16,384 | 8 | 0.348 |
| BM_HistogramRecord | 262,144 | 1 | 2.097 |
| BM_HistogramRecord | 262,144 | 2 | 2.412 |
| BM_HistogramRecord | 262,144 | 4 | 2.590 |
| BM_HistogramRecord | 262,144 | 8 | 3.890 |
| BM_SseParser | 1,024 | 1 | 0.306 |
| BM_SseParser | 1,024 | 2 | 0.331 |
| BM_SseParser | 1,024 | 4 | 0.359 |
| BM_SseParser | 1,024 | 8 | 0.541 |
| BM_SseParser | 65,536 | 1 | 1058.930 |
| BM_SseParser | 65,536 | 2 | 1064.873 |
| BM_SseParser | 65,536 | 4 | 1104.403 |
| BM_SseParser | 65,536 | 8 | 1560.843 |
