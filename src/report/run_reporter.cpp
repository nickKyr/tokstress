#include "tokstress/report/run_reporter.hpp"

#include <memory>

#include "tokstress/report/csv_reporter.hpp"
#include "tokstress/report/json_summary_reporter.hpp"
#include "tokstress/report/jsonl_raw_reporter.hpp"
#include "tokstress/report/progress_reporter.hpp"
#include "tokstress/report/stdout_table_reporter.hpp"

namespace tokstress::report {

MultiReporter make_run_reporter(bool summary_table) {
    MultiReporter reporter;
    reporter.add(std::make_unique<ProgressReporter>());
    if (summary_table) {
        reporter.add(std::make_unique<StdoutTableReporter>());
    }
    reporter.add(std::make_unique<JsonSummaryReporter>());
    reporter.add(std::make_unique<JsonlRawReporter>());
    reporter.add(std::make_unique<CsvReporter>());
    return reporter;
}

}  // namespace tokstress::report
