#pragma once
// run/RunOrchestrator.h — manages per-run driver threads.
//
// When the Server pushes a ConfigureRun, the orchestrator validates it,
// creates a RunDriver for the appropriate mode, and starts it on a new
// thread.  All runs multiplex through the StreamClient.
//
// Thread safety: all public methods are thread-safe.
//
// Architectural rules (Section 4.4 of req.md):
//  - `sequence` and `timestamp` are stamped HERE and nowhere else.
//  - HAL exceptions / timeouts / cancellation are caught here and synthesized
//    into TestResult with ERROR / TIMEOUT / ABORTED status.
//  - HalInvokeFn returns std::vector<hal::TestResult>; adapters set all
//    content fields; runner stamps sequence and timestamp.

#include "spool/Spool.h"
#include "stream/StreamClient.h"
#include "client_service.pb.h"

// lib_base.h brings in hal::TestResult, hal::Status, etc.
#include "lib_base.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace acadia::stream {
    class TestResultBatch;
}

namespace zion::client {

// HAL invocation callback.
// Returns one or more TestResult objects per call (one call == one tick).
// Implementations MUST NOT set sequence or timestamp; the runner stamps them.
using HalInvokeFn = std::function<
    std::vector<hal::TestResult>(const std::string& module_id,
                                  int mode,
                                  const std::vector<uint8_t>& config_bytes)>;

// Why a module cannot be run; empty when it can.
using RefusalFn = std::function<std::string(const std::string& module_id)>;

struct RunContext {
    std::string              run_id;
    std::string              module_id;
    int                      mode        = 0;  // acadia::stream::ExecutionMode
    std::chrono::milliseconds interval{1000};  // between two ticks
    std::chrono::milliseconds duration{0};     // 0 = until stopped
    hal::common::EventCondition condition;     // EVENT_BASED only
    std::vector<uint8_t>     config_blob;      // serialised Any
    std::atomic<bool>        paused{false};
    std::atomic<bool>        stop{false};
    std::atomic<bool>        cancelled{false}; // stopped by the server
    std::atomic<int64_t>     batch_seq{0};
    std::mutex               state_mtx;        // orders the writes of the run state
    bool                     done = false;     // the driver has recorded the end
    std::string              type_url;         // result type URL
    uint64_t                 next_sequence = 0; // monotonic per-run counter (stamped by runner)
};

class RunOrchestrator {
public:
    // Without `refusal` every module is accepted.
    RunOrchestrator(Spool& spool, StreamClient& stream, HalInvokeFn hal_fn,
                    RefusalFn refusal = {});
    ~RunOrchestrator();

    RunOrchestrator(const RunOrchestrator&)            = delete;
    RunOrchestrator& operator=(const RunOrchestrator&) = delete;

    // Handle incoming server commands (called from stream thread).
    void on_configure(const acadia::stream::ConfigureRun& msg);
    void on_start(const std::string& run_id);
    void on_pause(const std::string& run_id);
    void on_resume(const std::string& run_id);
    void on_stop(const std::string& run_id);

    // Handle ACK from server.
    void on_batch_ack(const std::string& run_id, int64_t batch_seq);

    // The id of a run that is going on; "_system" when there is none.
    std::string active_run_id();

    // Stop all active runs (shutdown).
    void stop_all();

private:
    struct RunEntry {
        std::shared_ptr<RunContext> ctx;
        std::thread                 thread;
    };

    void driver_thread(std::shared_ptr<RunContext> ctx);
    void run_single_shot(RunContext& ctx);
    void run_long_term(RunContext& ctx);
    void run_monitoring(RunContext& ctx);
    void run_event_based(RunContext& ctx);

    // Stamp sequence and timestamp on each result, then flush to spool/stream.
    void flush_results(RunContext& ctx,
                       std::vector<hal::TestResult> results,
                       bool terminal);

    // Synthesize a special-status result (TIMEOUT, ABORTED, ERROR) and flush.
    void flush_synthetic(RunContext& ctx,
                         hal::Status status,
                         const std::string& error_message,
                         bool terminal);

    Spool&          spool_;
    StreamClient&   stream_;
    HalInvokeFn     hal_fn_;
    RefusalFn       refusal_;

    mutable std::mutex mtx_;
    std::unordered_map<std::string, RunEntry> runs_;
    std::unordered_map<std::string, acadia::stream::ConfigureRun> pending_configs_;
};

} // namespace zion::client
