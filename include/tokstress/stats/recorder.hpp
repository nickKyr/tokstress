#pragma once

#include <atomic>
#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include "tokstress/stats/histogram.hpp"
#include "tokstress/stats/prepare_waits.hpp"
#include "tokstress/stats/record.hpp"
#include "tokstress/time.hpp"

namespace tokstress::stats {

/// Counters the progress reporter polls at ~10 Hz. Relaxed atomics only: a stale read on a
/// progress line costs nothing and is never used for correctness.
/// Padded to a cache line per field group so the worker's hot-path increments never bounce a
/// cache line shared with the (different-thread) progress reads of *another* worker's counters.
struct alignas(64) LiveCounters {
    std::atomic<std::uint64_t> started{0};
    std::atomic<std::uint64_t> completed{0};
    std::atomic<std::uint64_t> errors{0};
    std::atomic<std::uint64_t> output_tokens{0};
};
static_assert(sizeof(LiveCounters) % 64 == 0, "alignas(64) pads LiveCounters to whole cache lines");

/// Owned by exactly one worker thread. Every member is written only by that thread during the
/// run; `Aggregator` reads it only after the worker has stopped, so there is no cross-thread
/// synchronization on the hot path at all (not even atomics) beyond `LiveCounters`.
class WorkerRecorder {
public:
    /// `expected_requests` sizes nothing load-bearing any more (see the `std::deque` note below);
    /// kept so callers can still hint capacity-adjacent behaviour without it mattering for
    /// correctness.
    explicit WorkerRecorder(std::size_t /*expected_requests*/) {}

    /// Returns the next record slot, pre-stamped with `seq`/`worker`/`warmup`. A `std::deque`
    /// (not `std::vector`) backs storage so this reference - and any pointer taken into it,
    /// e.g. by `Worker` for drain-time truncation - stays valid for the recorder's whole
    /// lifetime, even as more records are appended.
    [[nodiscard]] RequestRecord& start_record(std::uint64_t seq, std::uint16_t worker,
                                              bool warmup) {
        records_.push_back(RequestRecord{});
        RequestRecord& rec = records_.back();
        rec.seq = seq;
        rec.worker = worker;
        rec.warmup = warmup;
        return rec;
    }

    // TTFT/TPOT/E2E are *not* recorded here: they are fully derivable from a `RequestRecord`'s
    // own timestamps (see RequestRecord::ttft/tpot/e2e), so `Aggregator` recomputes them from
    // `records()` instead - which is also what lets it exclude warm-up requests correctly. ITL
    // and schedule-delay have no per-record home (ITL is a per-*token* gap; schedule-delay would
    // be redundant with `sent - scheduled` but is cheap to pre-compute), so they are recorded
    // directly - and the caller must not record a warm-up sample (or, for ITL, a sample of a
    // request that failed), or it would leak into these
    // histograms with no record-level flag for Aggregator to filter by.
    void record_itl(Duration d) { itl_.record(d.count()); }
    void record_schedule_delay(Duration d) {
        schedule_delay_.record(d.count() < 0 ? 0 : d.count());
    }

    /// The same goes for the wait for a request to be prepared: not for warm-up requests.
    void record_prepare_wait(Duration waited) { prepare_waits_.record(waited); }

    [[nodiscard]] const std::deque<RequestRecord>& records() const noexcept { return records_; }
    [[nodiscard]] const Histogram& itl_histogram() const noexcept { return itl_; }
    [[nodiscard]] const Histogram& schedule_delay_histogram() const noexcept {
        return schedule_delay_;
    }
    [[nodiscard]] const PrepareWaits& prepare_waits() const noexcept { return prepare_waits_; }

    /// A redirect's `Location` (already made printable): the first one is kept, for the hint.
    void note_redirect(const std::string& location) {
        if (!redirect_location_ && !location.empty()) {
            redirect_location_ = location;
        }
    }
    [[nodiscard]] const std::optional<std::string>& redirect_location() const noexcept {
        return redirect_location_;
    }

private:
    std::deque<RequestRecord> records_;
    Histogram itl_;
    Histogram schedule_delay_;
    PrepareWaits prepare_waits_;
    std::optional<std::string> redirect_location_;
};

}  // namespace tokstress::stats
