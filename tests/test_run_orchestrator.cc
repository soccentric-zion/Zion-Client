// tests/test_run_orchestrator.cc — Integration tests for RunOrchestrator.
//
// Per Section 5.3 of req.md:
//  - SINGLE_SHOT: sequence == 0, timestamp set, exactly one result batch
//  - LONG_TERM: monotonic sequences, timestamps monotonic-ish
//  - TIMEOUT synthesis: HAL throws → status == TIMEOUT
//  - ABORTED synthesis: stop requested → final result status == ABORTED
//
// Uses an in-memory Spool (:memory:) and a no-op StreamClient stub.

#include <gtest/gtest.h>
#include <google/protobuf/unknown_field_set.h>
#include <sqlite3.h>

#include "run/RunOrchestrator.h"
#include "hal_bridge/ResultSerializer.h"
#include "registry/AdapterRegistry.h"
#include "registry/adapters/gpio_adapter.h"
#include "client_service.pb.h"

#include <chrono>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>
#include <atomic>

namespace {

using namespace zion::client;
using namespace acadia::stream;

// ─── Minimal Spool (in-memory) ────────────────────────────────────────────────

std::unique_ptr<Spool> make_mem_spool() {
    static std::atomic<int> counter{0};
    // Use a unique temp path for each test.
    auto path = std::filesystem::temp_directory_path() /
                ("test_spool_" + std::to_string(counter++) + ".db");
    return std::make_unique<Spool>(path.string(), 64 * 1024 * 1024, 16 * 1024 * 1024);
}

// ─── No-op StreamClient stub ─────────────────────────────────────────────────
// We use the real StreamClient but don't connect; send() returns false.
// Batches are still spooled so we can read them back.

StreamClient make_stub_stream() {
    StreamClientConfig cfg;
    cfg.server_address = "127.0.0.1";
    cfg.server_port    = 19999;  // Nothing listening here
    return StreamClient{cfg, [](const ServerMessage&) {}};
}

// ─── HAL stubs ────────────────────────────────────────────────────────────────

// Returns a single PASS result per call.
static std::vector<hal::TestResult> hal_stub_pass(
    const std::string& module_id, int /*mode*/, const std::vector<uint8_t>&)
{
    hal::TestResult r;
    r.module_id     = module_id;
    r.test_id       = "stub_test";
    r.name          = "Stub Test";
    r.output.status = hal::Status::PASS;
    r.output.severity = hal::Severity::INFO;
    r.output.metrics["value"] = int64_t{1};
    return {r};
}

// Throws to simulate a HAL exception / timeout.
static std::vector<hal::TestResult> hal_stub_throw(
    const std::string&, int, const std::vector<uint8_t>&)
{
    throw std::runtime_error("simulated HAL timeout");
}

// Returns empty (EVENT_BASED: no event fired).
static std::vector<hal::TestResult> hal_stub_empty(
    const std::string&, int, const std::vector<uint8_t>&)
{
    return {};
}

// ─── Helpers ─────────────────────────────────────────────────────────────────

ConfigureRun make_configure(const std::string& run_id,
                             const std::string& module_id = "cpu",
                             int mode = 1 /* SINGLE_SHOT */) {
    ConfigureRun cfg;
    cfg.set_run_id(run_id);
    cfg.set_module_id(module_id);
    cfg.set_mode(static_cast<hal::common::ExecutionMode>(mode));
    return cfg;
}

// ─── SINGLE_SHOT tests ────────────────────────────────────────────────────────

TEST(RunOrchestrator, SingleShotSequenceIsZero) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run1", "cpu", 1));
    orch.on_start("run1");
    // Give the driver thread time to complete.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    orch.stop_all();

    auto batches = spool->fetch_unacked(10);
    ASSERT_FALSE(batches.empty());

    // Deserialize first batch and verify sequence == 0.
    TestResultBatch batch;
    ASSERT_TRUE(batch.ParseFromArray(batches[0].payload.data(),
                                     static_cast<int>(batches[0].payload.size())));
    ASSERT_GE(batch.samples_size(), 1);
    // Unpack the TestResult from the Any payload.
    hal::common::TestResult proto_result;
    ASSERT_TRUE(batch.samples(0).payload().UnpackTo(&proto_result));
    EXPECT_EQ(proto_result.sequence(), 0u);
}

TEST(RunOrchestrator, SingleShotTimestampSet) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    auto before = std::chrono::system_clock::now();
    orch.on_configure(make_configure("run2", "cpu", 1));
    orch.on_start("run2");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    orch.stop_all();
    auto after = std::chrono::system_clock::now();

    auto batches = spool->fetch_unacked(10);
    ASSERT_FALSE(batches.empty());

    TestResultBatch batch;
    ASSERT_TRUE(batch.ParseFromArray(batches[0].payload.data(),
                                     static_cast<int>(batches[0].payload.size())));
    ASSERT_GE(batch.samples_size(), 1);

    hal::common::TestResult proto_result;
    ASSERT_TRUE(batch.samples(0).payload().UnpackTo(&proto_result));

    auto ts = zion::client::hal_bridge::from_proto(proto_result.timestamp());
    EXPECT_GE(ts, before);
    EXPECT_LE(ts, after);
}

TEST(RunOrchestrator, SingleShotTerminalBatch) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run3", "cpu", 1));
    orch.on_start("run3");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    orch.stop_all();

    auto batches = spool->fetch_unacked(10);
    ASSERT_FALSE(batches.empty());
    TestResultBatch batch;
    ASSERT_TRUE(batch.ParseFromArray(batches[0].payload.data(),
                                     static_cast<int>(batches[0].payload.size())));
    EXPECT_TRUE(batch.terminal());
}

// ─── HAL exception → ERROR synthesis ─────────────────────────────────────────

TEST(RunOrchestrator, HalExceptionProducesErrorResult) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_throw);

    orch.on_configure(make_configure("run_err", "cpu", 1));
    orch.on_start("run_err");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    orch.stop_all();

    auto batches = spool->fetch_unacked(10);
    ASSERT_FALSE(batches.empty());

    TestResultBatch batch;
    ASSERT_TRUE(batch.ParseFromArray(batches[0].payload.data(),
                                     static_cast<int>(batches[0].payload.size())));
    ASSERT_GE(batch.samples_size(), 1);
    EXPECT_EQ(batch.samples(0).status(), hal::common::TEST_STATUS_ERROR);
}

// ─── Monotonic sequences for LONG_TERM ────────────────────────────────────────

TEST(RunOrchestrator, LongTermMonotonicSequence) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();

    // Use a counter to verify monotonicity.
    std::vector<uint64_t> sequences;
    std::mutex seq_mtx;

    auto hal_counting = [&](const std::string& module_id, int mode,
                             const std::vector<uint8_t>& cfg) -> std::vector<hal::TestResult> {
        return hal_stub_pass(module_id, mode, cfg);
    };

    RunOrchestrator orch(*spool, stream, hal_counting);
    orch.on_configure(make_configure("run_lt", "cpu", 2 /* LONG_TERM */));
    orch.on_start("run_lt");

    // Let it run for ~3 ticks (1 Hz), then stop.
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    orch.on_stop("run_lt");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    auto batches = spool->fetch_unacked(20);
    ASSERT_GE(batches.size(), 2u);  // At least 2 non-terminal batches

    uint64_t prev_seq = 0;
    bool first = true;
    for (const auto& row : batches) {
        TestResultBatch batch;
        if (!batch.ParseFromArray(row.payload.data(),
                                   static_cast<int>(row.payload.size()))) continue;
        for (int i = 0; i < batch.samples_size(); ++i) {
            hal::common::TestResult pr;
            if (!batch.samples(i).payload().UnpackTo(&pr)) continue;
            if (first) {
                first = false;
                EXPECT_EQ(pr.sequence(), 0u);
            } else {
                EXPECT_GT(pr.sequence(), prev_seq);
            }
            prev_seq = pr.sequence();
        }
    }
}

// ─── ABORTED synthesis on stop ────────────────────────────────────────────────

TEST(RunOrchestrator, StopDuringLongTermProducesAborted) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run_ab", "cpu", 2 /* LONG_TERM */));
    orch.on_start("run_ab");
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    orch.on_stop("run_ab");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    auto batches = spool->fetch_unacked(20);
    ASSERT_FALSE(batches.empty());

    // Find the terminal batch.
    bool found_aborted = false;
    for (const auto& row : batches) {
        TestResultBatch batch;
        if (!batch.ParseFromArray(row.payload.data(),
                                   static_cast<int>(row.payload.size()))) continue;
        if (batch.terminal()) {
            for (int i = 0; i < batch.samples_size(); ++i) {
                if (batch.samples(i).status() == hal::common::TEST_STATUS_ABORTED) {
                    found_aborted = true;
                }
            }
        }
    }
    EXPECT_TRUE(found_aborted);
}

bool listed(const Spool& spool, const std::string& run_id) {
    for (const auto& rs : spool.all_run_states())
        if (rs.run_id == run_id) return true;
    return false;
}

// ─── Logs the server has are removed ─────────────────────────────────────────

int rows_in(const std::string& db_path, const char* count_sql) {
    sqlite3* db = nullptr;
    sqlite3_stmt* stmt = nullptr;
    int n = -1;
    if (sqlite3_open(db_path.c_str(), &db) == SQLITE_OK &&
        sqlite3_prepare_v2(db, count_sql, -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        n = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return n;
}

TEST(Spool, AcknowledgedLogBatchesAreRemoved) {
    const auto path = (std::filesystem::temp_directory_path() / "test_spool_logs.db").string();
    std::filesystem::remove(path);
    Spool spool(path);
    for (int i = 1; i <= 3; ++i) spool.insert_log("_system", i, Bytes{1, 2, 3});

    spool.ack_log("_system", 1);
    spool.ack_log("_system", 3);

    EXPECT_EQ(rows_in(path, "SELECT COUNT(*) FROM log_batches"), 1);
    const auto left = spool.fetch_unacked_logs();
    ASSERT_EQ(left.size(), 1u);
    EXPECT_EQ(left[0].batch_seq, 2);
}

// ─── Finished runs are forgotten once the server has everything ──────────────

TEST(RunOrchestrator, FinishedRunIsForgottenOnceAcked) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run_done", "cpu", 1));
    orch.on_start("run_done");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // Finished but not acknowledged: the server still has to hear about it.
    ASSERT_TRUE(listed(*spool, "run_done"));

    for (const auto& row : spool->fetch_unacked(10))
        orch.on_batch_ack(row.run_id, row.batch_seq);
    EXPECT_FALSE(listed(*spool, "run_done"));
}

TEST(RunOrchestrator, RunningRunIsKeptWhenItsBatchesAreAcked) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run_live", "cpu", 2 /* LONG_TERM */));
    orch.on_start("run_live");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (const auto& row : spool->fetch_unacked(10))
        orch.on_batch_ack(row.run_id, row.batch_seq);
    EXPECT_TRUE(listed(*spool, "run_live"));
}

// ─── Only the chosen tests run ───────────────────────────────────────────────

TEST(RunOrchestrator, OnlyTheSelectedTestRuns) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    AdapterRegistry adapters;
    adapters.register_adapter(std::make_unique<GpioAdapter>());
    RunOrchestrator orch(*spool, stream,
        [&](const std::string& id, int mode, const std::vector<uint8_t>& cfg) {
            return adapters.invoke(id, mode, cfg);
        });

    // A hal.modules.gpio.Config: field 1, repeated string test_names.
    google::protobuf::UnknownFieldSet gpio_config;
    gpio_config.AddLengthDelimited(1)->assign("testGpioin1");
    std::string value;
    ASSERT_TRUE(gpio_config.SerializeToString(&value));
    auto cfg = make_configure("run_sel", "gpio", 1);
    cfg.mutable_module_config()->set_type_url("type.googleapis.com/hal.modules.gpio.Config");
    cfg.mutable_module_config()->set_value(value);

    orch.on_configure(cfg);
    orch.on_start("run_sel");
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    orch.stop_all();

    auto batches = spool->fetch_unacked(10);
    ASSERT_EQ(batches.size(), 1u);
    TestResultBatch batch;
    ASSERT_TRUE(batch.ParseFromArray(batches[0].payload.data(),
                                     static_cast<int>(batches[0].payload.size())));
    ASSERT_EQ(batch.samples_size(), 1);
    hal::common::TestResult result;
    ASSERT_TRUE(batch.samples(0).payload().UnpackTo(&result));
    EXPECT_EQ(result.name(), "testGpioin1");
}

// ─── Interval and duration of long runs ─────────────────────────────────────

std::vector<TestResultBatch> batches_of(const Spool& spool, const std::string& run_id) {
    std::vector<TestResultBatch> out;
    for (const auto& row : spool.fetch_unacked(1000)) {
        TestResultBatch batch;
        if (row.run_id == run_id &&
            batch.ParseFromArray(row.payload.data(), static_cast<int>(row.payload.size())))
            out.push_back(std::move(batch));
    }
    return out;
}

TEST(RunOrchestrator, LongRunEndsAfterItsDurationAsCompleted) {
    for (int mode : {2 /* LONG_TERM */, 3 /* MONITORING */}) {
        auto spool = make_mem_spool();
        auto stream = make_stub_stream();
        RunOrchestrator orch(*spool, stream, hal_stub_pass);

        auto cfg = make_configure("run_timed", "cpu", mode);
        cfg.mutable_common()->set_interval_ms(100);
        cfg.mutable_common()->set_duration_ms(600);
        orch.on_configure(cfg);
        orch.on_start("run_timed");
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));

        const auto batches = batches_of(*spool, "run_timed");
        ASSERT_GE(batches.size(), 5u);  // 6 ticks and the final batch
        EXPECT_LE(batches.size(), 8u);
        EXPECT_TRUE(batches.back().terminal());
        EXPECT_EQ(batches.back().state(), RunState::COMPLETED);
        for (const auto& b : batches)
            for (const auto& s : b.samples())
                EXPECT_EQ(s.status(), hal::common::TEST_STATUS_PASS);
    }
}

TEST(RunOrchestrator, LongIntervalDoesNotDelayTheStop) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    auto cfg = make_configure("run_slow", "cpu", 2);
    cfg.mutable_common()->set_interval_ms(60000);
    orch.on_configure(cfg);
    orch.on_start("run_slow");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const auto t0 = std::chrono::steady_clock::now();
    orch.stop_all();
    EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(1));
}

// ─── Event runs fire on the chosen condition ────────────────────────────────

static std::vector<hal::TestResult> hal_stub_two(
    const std::string& module_id, int, const std::vector<uint8_t>&)
{
    hal::TestResult a;
    a.module_id = module_id;
    a.test_id = a.name = "testA";
    a.output.status = hal::Status::PASS;
    a.output.metrics["temp_c"] = 85.0;
    hal::TestResult b = a;
    b.test_id = b.name = "testB";
    b.output.status = hal::Status::FAIL;
    b.output.metrics["temp_c"] = int64_t{10};
    return {a, b};
}

// Runs one event run and returns the names of the tests it reported.
std::set<std::string> fired(const hal::common::EventCondition& condition) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_two);

    auto cfg = make_configure("run_ev", "cpu", 4 /* EVENT_BASED */);
    cfg.mutable_common()->set_poll_interval_ms(50);
    cfg.mutable_common()->set_duration_ms(300);
    *cfg.mutable_condition() = condition;
    orch.on_configure(cfg);
    orch.on_start("run_ev");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));

    const auto batches = batches_of(*spool, "run_ev");
    EXPECT_FALSE(batches.empty());
    if (!batches.empty()) {
        EXPECT_TRUE(batches.back().terminal());  // the duration ended it
    }
    std::set<std::string> names;
    for (const auto& batch : batches)
        for (const auto& sample : batch.samples()) {
            hal::common::TestResult result;
            if (sample.payload().UnpackTo(&result)) names.insert(result.name());
        }
    return names;
}

hal::common::EventCondition on_test(const std::string& name, bool pass) {
    hal::common::EventCondition c;
    c.set_test_name(name);
    c.set_expected_pass(pass);
    return c;
}

hal::common::EventCondition on_expression(const std::string& text) {
    hal::common::EventCondition c;
    c.set_expression(text);
    return c;
}

using Names = std::set<std::string>;

TEST(RunOrchestrator, EventFiresOnNamedTestWithExpectedResult) {
    EXPECT_EQ(fired(on_test("testA", true)), Names{"testA"});
    EXPECT_EQ(fired(on_test("testB", false)), Names{"testB"});
    EXPECT_EQ(fired(on_test("testB", true)), Names{});
}

TEST(RunOrchestrator, EventFiresOnMetricExpression) {
    EXPECT_EQ(fired(on_expression("temp_c > 80")), Names{"testA"});
    EXPECT_EQ(fired(on_expression("temp_c<=10")), Names{"testB"});
    EXPECT_EQ(fired(on_expression("temp_c > 90.5")), Names{});
}

TEST(RunOrchestrator, EventWithoutConditionFiresOnAnyNonPass) {
    EXPECT_EQ(fired({}), (Names{"testA", "testB"}));
}

TEST(RunOrchestrator, UnreadableConditionIsReported) {
    EXPECT_EQ(fired(on_expression("temp is high")), Names{"cpu"});
}

// ─── One test at a time per module ───────────────────────────────────────────

// Counts how many callers are inside run() at once.
class SlowAdapter final : public AdapterBase {
public:
    SlowAdapter(std::string id, std::atomic<int>& inside, std::atomic<int>& most)
        : id_(std::move(id)), inside_(inside), most_(most) {}
    std::string module_id() const override { return id_; }
    std::vector<hal::TestResult> run(int, const std::vector<uint8_t>&) override {
        const int now = ++inside_;
        for (int seen = most_; now > seen && !most_.compare_exchange_weak(seen, now);) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        --inside_;
        return {};
    }
private:
    std::string id_;
    std::atomic<int>& inside_;
    std::atomic<int>& most_;
};

// The most callers seen inside the two modules at the same time.
int most_at_once(const std::string& first, const std::string& second) {
    std::atomic<int> inside{0}, most{0};
    AdapterRegistry adapters;
    adapters.register_adapter(std::make_unique<SlowAdapter>("a", inside, most));
    adapters.register_adapter(std::make_unique<SlowAdapter>("b", inside, most));
    std::thread other([&] { adapters.invoke(first, 1, {}); });
    adapters.invoke(second, 1, {});
    other.join();
    return most;
}

TEST(AdapterRegistry, OneTestAtATimePerModule) {
    EXPECT_EQ(most_at_once("a", "a"), 1);
    EXPECT_EQ(most_at_once("a", "b"), 2);  // different hardware still runs together
}

// ─── Cancel ──────────────────────────────────────────────────────────────────

int state_of(const Spool& spool, const std::string& run_id) {
    for (const auto& rs : spool.all_run_states())
        if (rs.run_id == run_id) return rs.state;
    return -1;
}

// A test that is still in the HAL when the cancel arrives.
static std::vector<hal::TestResult> hal_stub_slow(
    const std::string& module_id, int mode, const std::vector<uint8_t>& cfg)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    return hal_stub_pass(module_id, mode, cfg);
}

TEST(RunOrchestrator, CancelledRunStaysCancelled) {
    for (int mode : {1 /* SINGLE_SHOT */, 2 /* LONG_TERM */}) {
        auto spool = make_mem_spool();
        auto stream = make_stub_stream();
        RunOrchestrator orch(*spool, stream, hal_stub_slow);

        orch.on_configure(make_configure("run_cancel", "cpu", mode));
        orch.on_start("run_cancel");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        orch.on_stop("run_cancel");
        orch.stop_all();  // has to wait for the thread that was cancelled

        EXPECT_EQ(state_of(*spool, "run_cancel"), RunState::CANCELLED) << "mode " << mode;
        const auto batches = batches_of(*spool, "run_cancel");
        ASSERT_FALSE(batches.empty()) << "mode " << mode;
        EXPECT_TRUE(batches.back().terminal());
        EXPECT_EQ(batches.back().state(), RunState::CANCELLED);
    }
}

TEST(RunOrchestrator, CancelBeforeStartDropsTheRun) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_pass);

    orch.on_configure(make_configure("run_never", "cpu", 1));
    orch.on_stop("run_never");
    orch.on_start("run_never");
    orch.stop_all();

    EXPECT_TRUE(batches_of(*spool, "run_never").empty());
}

// ─── Pause and resume ───────────────────────────────────────────────────────

TEST(RunOrchestrator, PausedRunIsReportedAsPausedAndResumesAtItsPace) {
    auto spool = make_mem_spool();
    auto stream = make_stub_stream();
    RunOrchestrator orch(*spool, stream, hal_stub_slow);

    auto cfg = make_configure("run_pause", "cpu", 2 /* LONG_TERM */);
    cfg.mutable_common()->set_interval_ms(500);
    orch.on_configure(cfg);
    orch.on_start("run_pause");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    orch.on_pause("run_pause");  // during the first tick
    EXPECT_EQ(state_of(*spool, "run_pause"), RunState::PAUSED);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));

    // The tick in progress finished; no other one ran.
    EXPECT_EQ(state_of(*spool, "run_pause"), RunState::PAUSED);
    ASSERT_EQ(batches_of(*spool, "run_pause").size(), 1u);
    EXPECT_EQ(batches_of(*spool, "run_pause")[0].state(), RunState::PAUSED);

    orch.on_resume("run_pause");
    EXPECT_EQ(state_of(*spool, "run_pause"), RunState::RUNNING);
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    // Ticks every 500 ms again, not the missed ones back to back.
    EXPECT_LE(batches_of(*spool, "run_pause").size(), 3u);
}

} // namespace
