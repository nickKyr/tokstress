# Benchmark results

Measures tokstress 0.5.0 (commit 414cded) on Apple M2 (8 cores, 16 GB), macOS 27.0.1, 2026-12-14, 3 repetitions per benchmark.

## End-to-end overhead

Measured minus configured TTFT/TPOT (ms) against the in-process mock: *exact* is the median over the requests, *histogram* the summary's p50 minus the configured value. *Mock delay* is how late the mock itself sent first tokens (p50, ms).
Criterion: both exact overheads within 1 ms; a run is valid only with a mock delay of at most 0.2 ms and no errors.

Median [min, max] of 3 repetitions; errors are the worst one.

Resolution: TTFT p50 comes from a histogram with 3 significant figures, so the histogram TTFT overhead moves in steps: 0.033 ms at the 50 ms TTFT of BM_E2eOverhead, 0.262 ms at the 500 ms TTFT of BM_E2eOverheadPaced. Values one step apart, such as 0.171 and 0.433 ms at 500 ms, are neighbouring steps of the same result, not a regression. The exact columns have no such steps.

| load | streams | workers | TTFT exact | TPOT exact | TTFT histogram | TPOT histogram | mock delay | req/s | errors | criterion |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| BM_E2eOverhead | 100 | 4 | 0.124 [0.117, 0.126] | 0.060 [0.056, 0.061] | 0.135 [0.135, 0.135] | 0.068 [0.060, 0.068] | 0.037 [0.036, 0.037] | 1,138 | 0 | met |
| BM_E2eOverhead | 100 | 8 | 0.124 [0.123, 0.125] | 0.061 [0.059, 0.061] | 0.135 [0.135, 0.135] | 0.068 [0.060, 0.068] | 0.037 [0.036, 0.037] | 1,141 | 0 | met |
| BM_E2eOverhead | 1,000 | 4 | 1.199 [0.361, 1.685] | 0.895 [0.270, 1.279] | 1.216 [0.364, 1.708] | 0.895 [0.273, 1.280] | 0.672 [0.231, 0.747] | 10,138 | 0 | trend |
| BM_E2eOverhead | 1,000 | 8 | 0.440 [0.436, 0.445] | 0.324 [0.322, 0.342] | 0.463 [0.463, 0.463] | 0.330 [0.330, 0.346] | 0.285 [0.281, 0.287] | 10,818 | 0 | trend |
| BM_E2eOverhead | 2,000 | 4 | 12.650 [11.982, 13.136] | 8.117 [8.114, 8.980] | 12.652 [11.997, 13.144] | 8.121 [8.121, 8.989] | 6.789 [6.700, 6.927] | 14,468 | 0 | trend |
| BM_E2eOverhead | 2,000 | 8 | 10.902 [9.597, 11.920] | 7.715 [6.710, 8.102] | 10.916 [9.605, 11.932] | 7.727 [6.712, 8.104] | 5.674 [5.089, 6.247] | 15,050 | 0 | trend |
| BM_E2eOverheadPaced | 2,000 | 4 | 0.092 [0.092, 0.093] | 0.061 [0.061, 0.063] | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.070] | 0.039 [0.039, 0.040] | 2,772 | 0 | met |
| BM_E2eOverheadPaced | 2,000 | 8 | 0.091 [0.091, 0.092] | 0.062 [0.061, 0.062] | 0.171 [0.171, 0.171] | 0.070 [0.070, 0.070] | 0.039 [0.039, 0.040] | 2,781 | 0 | met |

## Micro-benchmarks

Every thread processes the full n: equal times across threads mean perfect scaling.

| benchmark | n | threads | time [ms] |
|---|---:|---:|---:|
| BM_ChunkDecodeNlohmann | 1,024 | 1 | 1.532 |
| BM_ChunkDecodeNlohmann | 1,024 | 2 | 3.308 |
| BM_ChunkDecodeNlohmann | 1,024 | 4 | 1.917 |
| BM_ChunkDecodeNlohmann | 1,024 | 8 | 4.018 |
| BM_ChunkDecodeNlohmann | 16,384 | 1 | 24.663 |
| BM_ChunkDecodeNlohmann | 16,384 | 2 | 52.149 |
| BM_ChunkDecodeNlohmann | 16,384 | 4 | 29.655 |
| BM_ChunkDecodeNlohmann | 16,384 | 8 | 59.201 |
| BM_ChunkDecodeSimdjson | 1,024 | 1 | 0.109 |
| BM_ChunkDecodeSimdjson | 1,024 | 2 | 0.117 |
| BM_ChunkDecodeSimdjson | 1,024 | 4 | 0.139 |
| BM_ChunkDecodeSimdjson | 1,024 | 8 | 0.282 |
| BM_ChunkDecodeSimdjson | 16,384 | 1 | 1.427 |
| BM_ChunkDecodeSimdjson | 16,384 | 2 | 1.496 |
| BM_ChunkDecodeSimdjson | 16,384 | 4 | 1.607 |
| BM_ChunkDecodeSimdjson | 16,384 | 8 | 2.894 |
| BM_HistogramRecord | 16,384 | 1 | 0.155 |
| BM_HistogramRecord | 16,384 | 2 | 0.175 |
| BM_HistogramRecord | 16,384 | 4 | 0.192 |
| BM_HistogramRecord | 16,384 | 8 | 0.364 |
| BM_HistogramRecord | 262,144 | 1 | 2.085 |
| BM_HistogramRecord | 262,144 | 2 | 2.278 |
| BM_HistogramRecord | 262,144 | 4 | 2.539 |
| BM_HistogramRecord | 262,144 | 8 | 4.735 |
| BM_ReportDataOneHour | 1,000,000 | 1 | 184.858 |
| BM_ReportDataOneMinute | 60,000 | 1 | 11.389 |
| BM_SseParser | 1,024 | 1 | 0.300 |
| BM_SseParser | 1,024 | 2 | 0.323 |
| BM_SseParser | 1,024 | 4 | 0.358 |
| BM_SseParser | 1,024 | 8 | 0.609 |
| BM_SseParser | 65,536 | 1 | 1028.812 |
| BM_SseParser | 65,536 | 2 | 1060.086 |
| BM_SseParser | 65,536 | 4 | 1104.091 |
| BM_SseParser | 65,536 | 8 | 1662.752 |
