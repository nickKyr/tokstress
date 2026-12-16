find_package(GTest CONFIG REQUIRED)
include(GoogleTest)

add_executable(
  tokstress_tests
  unit/test_sse_parser.cpp
  unit/test_chunked_decoder.cpp
  unit/test_config.cpp
  unit/test_cli.cpp
  unit/test_arrival.cpp
  unit/test_workload.cpp
  unit/test_histogram.cpp
  unit/test_aggregator.cpp
  unit/test_backend_adapter.cpp
  unit/test_reporters.cpp
  unit/test_stdout_reporters.cpp
  unit/test_net_endpoint.cpp
  unit/test_run_control.cpp
  unit/test_failure_backoff.cpp
  unit/test_request_preparer.cpp
  unit/test_prompt_memory.cpp
  unit/test_thread_affinity.cpp
  unit/test_event_loop.cpp
  unit/test_sweep_runner.cpp
  unit/test_sweep_report.cpp
  unit/test_failure_hint.cpp
  unit/test_record_fields.cpp
  unit/test_changelog_section.cpp
  unit/test_log_bins.cpp
  unit/test_report_data.cpp
  unit/test_html_page.cpp
  unit/test_exact_overhead.cpp
  integration/test_closed_loop.cpp
  integration/test_poisson_rate.cpp
  integration/test_slo_goodput.cpp
  integration/test_finish_reason.cpp
  integration/test_accuracy.cpp
  integration/test_precise_timers.cpp
  integration/test_arrival_spacing.cpp
  integration/test_max_connections.cpp
  integration/test_errors.cpp
  integration/test_connection_faults.cpp
  integration/test_abort.cpp
  integration/test_prompt_limit.cpp
  integration/test_ipv6.cpp
  integration/test_address_book.cpp
  integration/test_request_timeout.cpp
  integration/test_ttft_timeout.cpp
  integration/test_warmup_exclusion.cpp
  integration/test_outputs.cpp
  integration/test_html_reporter.cpp
  integration/test_report_command.cpp
  integration/test_prompts.cpp
  integration/test_prepare_waits.cpp
  integration/test_extra_body.cpp
  integration/test_stream_framing.cpp
  unit/test_stream_fixture.cpp
  integration/test_shared_prefix.cpp
  integration/test_cli_subprocess.cpp
  integration/test_tls.cpp
  integration/test_sweep.cpp)
target_link_libraries(
  tokstress_tests
  PRIVATE tokstress::mock GTest::gtest_main nlohmann_json::nlohmann_json
          OpenSSL::Crypto project_warnings)
# Lets test_cli_subprocess.cpp exec the actual CLI binary end-to-end, rather
# than only testing the library that backs it.
target_compile_definitions(
  tokstress_tests
  PRIVATE TOKSTRESS_CLI_PATH="$<TARGET_FILE:tokstress_cli>"
          TOKSTRESS_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
          TOKSTRESS_SCRIPTS_DIR="${PROJECT_SOURCE_DIR}/scripts"
          TOKSTRESS_EXPECTED_VERSION="${PROJECT_VERSION}")
target_include_directories(tokstress_tests PRIVATE support)
add_dependencies(tokstress_tests tokstress_cli)

# Tests that take about 1.4 s or more. The pre-push hook skips them (ctest -LE
# slow); CI runs everything.
set(slow_tests
    AbortAfter.ClosedLoopServerDyingMidRun
    AbortAfter.DeadServerAtOneRequestPerTenSeconds
    AbortAfter.HalfSecondOutageAt1000PerSecondDoesNotAbort
    AbortAfter.LongGenerationsDoNotAbort
    AbortAfter.OutageLongerThanTheWindowAborts
    AbortAfter.TokensAreSignsOfLife
    ArrivalSpacing.*
    CliSubprocess.AbortAfterExitsOneWithAClearErrorAndPartialResults
    CliSubprocess.AbortingDuringWarmupOn404sPrintsTheHint
    CliSubprocess.SweepWritesEveryStepAndTheSweepFilesAndExitsZero
    ClosedLoopBackoff.BrokenStreams
    ClosedLoopBackoff.HttpErrors
    ClosedLoopBackoff.OpenLoopKeepsItsSchedule
    ClosedLoopBackoff.RetryAfter*
    ClosedLoopBackoff.TinyTimeouts
    ClosedLoopIntegration.ProducesAllDocumentedMetrics
    DeadServer.AbortAfterKeepsPartialResults
    DeadServer.ClosedLoopSlotsBackOffAfterConnectFailures
    Drain.StuckRequestsAreTruncatedInEveryMode
    MaxConnections.NeverSentIsConnectionWaitTimeoutWhicheverLimitFires
    MockMaxParallel.*
    MaxConnections.WaitIsPartOfTtftAndReportedSeparately
    PoissonRateIntegration.*
    PreciseTimers.*
    PrewarmRamp.ThousandsOfStreamsStartWithoutErrors
    Prompts.CachedTokensReportedByTheServerReachTheSummary
    Prompts.LongPromptsDoNotDelayTheSend
    Reconnect.DroppedConnectionsRecoverWithoutAbort
    Reconnect.ServerThatHangsUpDoesNotCauseAHotLoop
    RequestTimeout.StallInEveryResponsePhase
    StaleConnection.IdleCloseIsRetriedOnAFreshConnection
    SweepAgainstFourSlots.*
    WarmupExclusionIntegration.SlowWarmupDoesNotAffectMeasuredStatistics)
list(JOIN slow_tests ":" slow_filter)
# Tests whose checks depend on how fast the machine runs them (an upper limit on
# time, rate or lateness), so a busy machine can fail them. Labelled timing
# (ctest -L timing), so that CI can run them with RUN_SERIAL if needed. Split by
# whether they are slow too, because each test is discovered once, with all of
# its labels.
set(timing_slow_tests
    AbortAfter.ClosedLoopServerDyingMidRun
    AbortAfter.DeadServerAtOneRequestPerTenSeconds
    AbortAfter.OutageLongerThanTheWindowAborts
    Drain.StuckRequestsAreTruncatedInEveryMode
    MaxConnections.WaitIsPartOfTtftAndReportedSeparately
    PoissonRateIntegration.HoldsTargetRateAgainstASlowServer
    PreciseTimers.SendsArePunctualAndTheScheduleIsUnchanged)
set(timing_fast_tests
    AbortAfter.DeadServerAt1000PerSecond
    AbortAfter.DeadServerAt2PerSecondWaitsForThreeFailures
    Drain.ClosedLoopStillWaitsForRequestsThatFinishInTime
    MockTiming.JitterStopsAfterJitterDuration
    PrewarmRamp.GivesUpQuicklyIfNobodyCanConnect
    PrewarmRamp.RetriesUntilTheTimeoutIfOthersCanConnect
    PrewarmRamp.UnlimitedConnectTimeoutStillGivesUp
    Retry.LatencyRunsFromThePlannedSendNotFromTheRetry)
list(JOIN timing_slow_tests ":" timing_slow_filter)
list(JOIN timing_fast_tests ":" timing_fast_filter)
set(timing_filter "${timing_slow_filter}:${timing_fast_filter}")
# The accuracy criterion and timer precision: slow too, and also labelled
# accuracy (ctest -L accuracy). They only mean something in a Release build on a
# quiet machine; the accuracy CI job runs them with TOKSTRESS_REQUIRE_VALID=1,
# elsewhere they skip invalid runs.
set(accuracy_filter "AccuracyIntegration.*")
gtest_discover_tests(
  tokstress_tests TEST_FILTER "${slow_filter}-${timing_filter}"
  TEST_LIST tokstress_slow_tests
  PROPERTIES LABELS slow)
gtest_discover_tests(
  tokstress_tests TEST_FILTER "${timing_slow_filter}"
  TEST_LIST tokstress_timing_slow_tests
  PROPERTIES LABELS "slow;timing")
gtest_discover_tests(
  tokstress_tests TEST_FILTER "${timing_fast_filter}"
  TEST_LIST tokstress_timing_fast_tests
  PROPERTIES LABELS timing)
gtest_discover_tests(
  tokstress_tests TEST_FILTER "${accuracy_filter}"
  TEST_LIST tokstress_accuracy_tests
  PROPERTIES LABELS "slow;accuracy")
gtest_discover_tests(tokstress_tests TEST_FILTER
                     "-${slow_filter}:${accuracy_filter}:${timing_filter}")
