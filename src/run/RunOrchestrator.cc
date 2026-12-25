#include "run/RunOrchestrator.h"

#include "hal_bridge/ResultSerializer.h"
#include "run/EventCondition.h"
#include "client_service.pb.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>

using namespace acadia::stream;

namespace zion::client {

// ---------------------------------------------------------------------------
// ctor / dtor
// ---------------------------------------------------------------------------

RunOrchestrator::RunOrchestrator(Spool& spool,
                                   StreamClient& stream,
                                   HalInvokeFn hal_fn,
                                   RefusalFn refusal)
    : spool_(spool), stream_(stream), hal_fn_(std::move(hal_fn)),
      refusal_(std::move(refusal)) {
    // Left over from before a restart. The failed ones stay listed, so the
    // next hello tells the server.
    spool_.forget_finished_runs();
    spool_.fail_unfinished_runs();
}

RunOrchestrator::~RunOrchestrator() {
    stop_all();
}

// ---------------------------------------------------------------------------
// Server command handlers
// ---------------------------------------------------------------------------

void RunOrchestrator::on_configure(const ConfigureRun& msg) {
    const std::string& run_id = msg.run_id();
    spdlog::info("orchestrator: ConfigureRun run_id={} module={} mode={}",
                 run_id, msg.module_id(), static_cast<int>(msg.mode()));

    const std::string why_not = refusal_ ? refusal_(msg.module_id()) : "";

    std::lock_guard<std::mutex> lk(mtx_);

    // Send ACK back to server.
    ClientMessage ack_msg;
    auto* ack = ack_msg.mutable_configure_ack();
    ack->set_run_id(run_id);
    ack->set_ok(why_not.empty());
    if (why_not.empty()) {
        pending_configs_[run_id] = msg;
    } else {
        spdlog::warn("orchestrator: refused run_id={}: {}", run_id, why_not);
        pending_configs_.erase(run_id);
        ack->set_error(why_not);
        ack->set_field("module_id");
    }
    stream_.send(std::move(ack_msg));
}

void RunOrchestrator::on_start(const std::string& run_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (runs_.count(run_id)) {
        spdlog::warn("orchestrator: StartRun for run_id={} which was already started", run_id);
        return;
    }
    auto it = pending_configs_.find(run_id);
    if (it == pending_configs_.end()) {
        spdlog::warn("orchestrator: StartRun for unknown run_id={}", run_id);
        return;
    }
    const ConfigureRun& cfg = it->second;

    auto ctx = std::make_shared<RunContext>();
    ctx->run_id    = run_id;
    ctx->module_id = cfg.module_id();
    ctx->mode      = static_cast<int>(cfg.mode());
    ctx->type_url  = ""; // set per-module when known
    const auto& common = cfg.common();
    if (common.interval_ms() > 0)
        ctx->interval = std::chrono::milliseconds(common.interval_ms());
    if (cfg.mode() == hal::common::EVENT_BASED) {
        if (common.poll_interval_ms() > 0)
            ctx->interval = std::chrono::milliseconds(common.poll_interval_ms());
        else if (common.interval_ms() <= 0)
            ctx->interval = std::chrono::milliseconds(200);
        ctx->condition = cfg.condition();
    }
    if (!common.run_forever() && common.duration_ms() > 0)
        ctx->duration = std::chrono::milliseconds(common.duration_ms());

    // Serialize module_config Any bytes for HAL invocation.
    ctx->config_blob.resize(cfg.module_config().ByteSizeLong());
    cfg.module_config().SerializeToArray(
        ctx->config_blob.data(),
        static_cast<int>(ctx->config_blob.size()));

    // Persist run state to spool.
    spool_.upsert_run_state(run_id, static_cast<int>(RunState::RUNNING), 0);

    RunEntry entry;
    entry.ctx    = ctx;
    entry.thread = std::thread([this, c = ctx]{ driver_thread(c); });
    runs_[run_id] = std::move(entry);
    pending_configs_.erase(it);

    spdlog::info("orchestrator: started run_id={}", run_id);
}

void RunOrchestrator::on_pause(const std::string& run_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (auto it = runs_.find(run_id); it != runs_.end()) {
        RunContext& ctx = *it->second.ctx;
        std::lock_guard<std::mutex> state(ctx.state_mtx);
        if (ctx.done) return;
        ctx.paused.store(true);
        spool_.upsert_run_state(run_id, static_cast<int>(RunState::PAUSED), ctx.batch_seq);
    }
}

void RunOrchestrator::on_resume(const std::string& run_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (auto it = runs_.find(run_id); it != runs_.end()) {
        RunContext& ctx = *it->second.ctx;
        std::lock_guard<std::mutex> state(ctx.state_mtx);
        if (ctx.done) return;
        ctx.paused.store(false);
        spool_.upsert_run_state(run_id, static_cast<int>(RunState::RUNNING), ctx.batch_seq);
    }
}

void RunOrchestrator::on_stop(const std::string& run_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    pending_configs_.erase(run_id);
    if (auto it = runs_.find(run_id); it != runs_.end()) {
        // The driver sends the final batch and records the run as cancelled.
        // It is joined by stop_all(); waiting here would stall the stream.
        it->second.ctx->cancelled.store(true);
        it->second.ctx->stop.store(true);
    } else {
        spool_.delete_run_state(run_id);
    }
}

void RunOrchestrator::on_batch_ack(const std::string& run_id, int64_t batch_seq) {
    spool_.ack_batch(run_id, batch_seq);
    spool_.forget_finished_runs();
}

std::string RunOrchestrator::active_run_id() {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& [id, entry] : runs_) {
        std::lock_guard<std::mutex> state(entry.ctx->state_mtx);
        if (!entry.ctx->done) return id;
    }
    return "_system";
}

void RunOrchestrator::stop_all() {
    std::unique_lock<std::mutex> lk(mtx_);
    for (auto& [id, entry] : runs_) {
        entry.ctx->stop.store(true);
        if (entry.thread.joinable()) entry.thread.join();
    }
    runs_.clear();
}

// Sleep in short steps so that a stop is never held up by a long interval.
static void wait_until(const RunContext& ctx, std::chrono::steady_clock::time_point when) {
    using clock = std::chrono::steady_clock;
    while (!ctx.stop.load() && clock::now() < when) {
        std::this_thread::sleep_until(
            std::min(when, clock::now() + std::chrono::milliseconds(50)));
    }
}

// ---------------------------------------------------------------------------
// Driver thread dispatch
// ---------------------------------------------------------------------------

void RunOrchestrator::driver_thread(std::shared_ptr<RunContext> ctx) {
    try {
        // acadia::stream::ExecutionMode values match common.proto
        switch (ctx->mode) {
            case 1: run_single_shot(*ctx); break;
            case 2: run_long_term(*ctx);   break;
            case 3: run_monitoring(*ctx);  break;
            case 4: run_event_based(*ctx); break;
            default:
                spdlog::error("orchestrator: unknown mode {} for run_id={}",
                              ctx->mode, ctx->run_id);
        }
    } catch (const std::exception& e) {
        spdlog::error("orchestrator: run_id={} driver exception: {}",
                      ctx->run_id, e.what());
    }
    {
        std::lock_guard<std::mutex> state(ctx->state_mtx);
        ctx->done = true;
    }
    spool_.upsert_run_state(ctx->run_id,
                             static_cast<int>(ctx->cancelled ? RunState::CANCELLED
                                                             : RunState::COMPLETED),
                             ctx->batch_seq);
    spool_.forget_finished_runs();  // the ack may already be in
    spdlog::info("orchestrator: run_id={} driver finished", ctx->run_id);
}

// ---------------------------------------------------------------------------
// Flush results — stamp sequence + timestamp, serialize, spool, stream
// ---------------------------------------------------------------------------

void RunOrchestrator::flush_results(RunContext& ctx,
                                     std::vector<hal::TestResult> results,
                                     bool terminal) {
    using clock = std::chrono::system_clock;

    // Stamp sequence and timestamp on every result (spec: runner is the only
    // place that sets these).
    for (auto& r : results) {
        r.sequence  = ctx.next_sequence++;
        r.timestamp = clock::now();
    }

    // Build TestResultBatch protobuf.
    TestResultBatch batch;
    batch.set_run_id(ctx.run_id);
    batch.set_batch_seq(++ctx.batch_seq);
    batch.set_module_id(ctx.module_id);
    batch.set_mode(hal_bridge::execution_mode_from_int(ctx.mode));
    const auto live = ctx.paused ? RunState::PAUSED : RunState::RUNNING;
    batch.set_state(!terminal      ? live
                    : ctx.cancelled ? RunState::CANCELLED
                                    : RunState::COMPLETED);
    batch.set_terminal(terminal);

    for (const auto& r : results) {
        auto* sample = batch.add_samples();
        *sample->mutable_timestamp() = hal_bridge::to_proto(r.timestamp);
        sample->set_status(hal_bridge::to_proto(r.output.status));
        if (!r.output.error_message.empty())
            sample->set_error(r.output.error_message);
        // Pack the full TestResult into the Any payload.
        hal::common::TestResult proto_result = hal_bridge::to_proto(r);
        sample->mutable_payload()->PackFrom(proto_result);
        sample->set_type_url("type.googleapis.com/hal.common.TestResult");
    }

    // Empty terminal batch (e.g. ABORTED with no results from HAL).
    if (results.empty() && terminal) {
        // Nothing to add — the batch itself signals terminal.
    }

    // Serialize.
    Bytes bytes(batch.ByteSizeLong());
    batch.SerializeToArray(bytes.data(), static_cast<int>(bytes.size()));

    // Backpressure: block if spool is full (never silently drop).
    while (spool_.result_spool_full() && !ctx.stop.load()) {
        spdlog::warn("orchestrator: spool full — applying backpressure for run_id={}",
                     ctx.run_id);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    spool_.insert_batch(ctx.run_id, ctx.batch_seq, bytes);
    {
        std::lock_guard<std::mutex> state(ctx.state_mtx);
        spool_.upsert_run_state(ctx.run_id,
                                 static_cast<int>(ctx.paused ? RunState::PAUSED
                                                             : RunState::RUNNING),
                                 ctx.batch_seq);
    }

    ClientMessage msg;
    *msg.mutable_result_batch() = std::move(batch);
    stream_.send(std::move(msg));
}

void RunOrchestrator::flush_synthetic(RunContext& ctx,
                                       hal::Status status,
                                       const std::string& error_message,
                                       bool terminal) {
    hal::TestResult r;
    r.module_id           = ctx.module_id;
    r.test_id             = ctx.module_id;
    r.name                = ctx.module_id;
    r.output.status       = status;
    r.output.error_message = error_message;
    using sev = hal::Severity;
    switch (status) {
        case hal::Status::TIMEOUT: r.output.severity = sev::ERROR;    break;
        case hal::Status::ABORTED: r.output.severity = sev::WARNING;  break;
        case hal::Status::ERROR:   r.output.severity = sev::ERROR;    break;
        default:                   r.output.severity = sev::INFO;     break;
    }
    flush_results(ctx, {std::move(r)}, terminal);
}

// ---------------------------------------------------------------------------
// Single shot (T039)
// ---------------------------------------------------------------------------

void RunOrchestrator::run_single_shot(RunContext& ctx) {
    spdlog::info("orchestrator: single-shot run_id={} module={}",
                 ctx.run_id, ctx.module_id);

    // SINGLE_SHOT: sequence = 0, timestamp = now() after HAL returns.
    try {
        auto results = hal_fn_(ctx.module_id, ctx.mode, ctx.config_blob);
        if (results.empty()) {
            flush_synthetic(ctx, hal::Status::ERROR,
                            "HAL returned empty results for single-shot", true);
        } else {
            flush_results(ctx, std::move(results), true);
        }
    } catch (const std::exception& e) {
        spdlog::error("orchestrator: single-shot HAL exception run_id={}: {}",
                      ctx.run_id, e.what());
        flush_synthetic(ctx, hal::Status::ERROR,
                        std::string("HAL exception: ") + e.what(), true);
    }
}

// ---------------------------------------------------------------------------
// Long-term (T040) — one tick per interval until the duration is over
// ---------------------------------------------------------------------------

void RunOrchestrator::run_long_term(RunContext& ctx) {
    spdlog::info("orchestrator: long-term run_id={} module={} interval={}ms duration={}ms",
                 ctx.run_id, ctx.module_id, ctx.interval.count(), ctx.duration.count());

    using clock = std::chrono::steady_clock;
    const auto end = ctx.duration.count() > 0 ? clock::now() + ctx.duration
                                              : clock::time_point::max();
    auto next_tick = clock::now();

    while (!ctx.stop.load() && clock::now() < end) {
        // Backpressure: block if spool is full
        while (spool_.result_spool_full() && !ctx.stop.load()) {
            spdlog::warn("orchestrator: spool full, pausing run_id={}", ctx.run_id);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        while (ctx.paused.load() && !ctx.stop.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));

        if (ctx.stop.load() || clock::now() >= end) break;

        try {
            auto results = hal_fn_(ctx.module_id, ctx.mode, ctx.config_blob);
            flush_results(ctx, std::move(results), false);
        } catch (const std::exception& e) {
            spdlog::error("orchestrator: long-term HAL exception run_id={}: {}",
                          ctx.run_id, e.what());
            flush_synthetic(ctx, hal::Status::ERROR,
                            std::string("HAL exception: ") + e.what(), false);
        }

        // A slow test or a pause does not make the missed ticks run back to back.
        next_tick = std::max(next_tick + ctx.interval, clock::now());
        wait_until(ctx, std::min(next_tick, end));
    }

    if (ctx.stop.load()) {
        flush_synthetic(ctx, hal::Status::ABORTED, "cancelled by server", true);
    } else {
        flush_results(ctx, {}, true);  // the duration is over
    }
}

// ---------------------------------------------------------------------------
// Monitoring (T041) — same loop as long-term; HAL enriches monitoring map
// ---------------------------------------------------------------------------

void RunOrchestrator::run_monitoring(RunContext& ctx) {
    spdlog::info("orchestrator: monitoring run_id={} module={}",
                 ctx.run_id, ctx.module_id);
    // Monitoring mode is identical to long-term from the runner's perspective;
    // the HAL adapter populates output.monitoring for MONITORING mode results.
    run_long_term(ctx);
}

// ---------------------------------------------------------------------------
// Event-based (T042)
// ---------------------------------------------------------------------------

void RunOrchestrator::run_event_based(RunContext& ctx) {
    spdlog::info("orchestrator: event-based run_id={} module={}",
                 ctx.run_id, ctx.module_id);

    if (!readable(ctx.condition)) {
        flush_synthetic(ctx, hal::Status::ERROR,
                        "unreadable event condition: " + ctx.condition.expression(), true);
        return;
    }

    using clock = std::chrono::steady_clock;
    const auto end = ctx.duration.count() > 0 ? clock::now() + ctx.duration
                                              : clock::time_point::max();
    auto next_keepalive = clock::now() + std::chrono::seconds(1);

    while (!ctx.stop.load() && clock::now() < end) {
        while (ctx.paused.load() && !ctx.stop.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(50));

        if (ctx.stop.load()) break;

        try {
            auto results = fired(ctx.condition,
                                 hal_fn_(ctx.module_id, ctx.mode, ctx.config_blob));

            auto now = clock::now();
            if (!results.empty()) {
                flush_results(ctx, std::move(results), false);
                next_keepalive = now + std::chrono::seconds(1);
            } else if (now >= next_keepalive) {
                // Keepalive: empty terminal=false batch to signal liveness.
                flush_results(ctx, {}, false);
                next_keepalive = now + std::chrono::seconds(1);
            }
        } catch (const std::exception& e) {
            spdlog::error("orchestrator: event-based HAL exception run_id={}: {}",
                          ctx.run_id, e.what());
            flush_synthetic(ctx, hal::Status::ERROR,
                            std::string("HAL exception: ") + e.what(), false);
        }

        wait_until(ctx, std::min(clock::now() + ctx.interval, end));
    }

    if (ctx.stop.load()) {
        flush_synthetic(ctx, hal::Status::ABORTED, "cancelled by server", true);
    } else {
        flush_results(ctx, {}, true);  // the duration is over
    }
}

} // namespace zion::client
