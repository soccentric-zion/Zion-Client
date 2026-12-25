// HalService, the SDK's front door, over a real gRPC channel.
#include "hal_service/HalServiceImpl.h"

#include "hal_service.grpc.pb.h"

#include <google/protobuf/unknown_field_set.h>
#include <grpcpp/grpcpp.h>
#include <gtest/gtest.h>

#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace zion::client;

namespace {

hal::TestResult result(const std::string& name, hal::Status status, double temp) {
    hal::TestResult r;
    r.module_id = "fake";
    r.test_id = r.name = name;
    r.output.status = status;
    r.output.metrics["temp_c"] = temp;
    return r;
}

// Passes "cold" and fails "hot"; remembers the config of the last call.
class FakeAdapter final : public AdapterBase {
public:
    std::string module_id() const override { return "fake"; }
    std::vector<hal::TestResult> run(int, const std::vector<uint8_t>& config) override {
        std::lock_guard<std::mutex> lk(mtx_);
        config_ = config;
        return {result("cold", hal::Status::PASS, 10),
                result("hot", hal::Status::FAIL, 90)};
    }
    std::string config() {
        std::lock_guard<std::mutex> lk(mtx_);
        return {config_.begin(), config_.end()};
    }

private:
    std::mutex mtx_;
    std::vector<uint8_t> config_;
};

using Stream = grpc::ClientReader<hal::common::ResultEnvelope>;

// The `results` of the module's Result message in the payload, read without the
// module's generated code, as field 2 of every module Result.
std::vector<hal::common::TestResult> results_of(const hal::common::ResultEnvelope& env) {
    EXPECT_EQ(env.payload().type_url(),
              "type.googleapis.com/hal.modules." + env.module_id() + ".Result");
    google::protobuf::UnknownFieldSet fields;
    EXPECT_TRUE(fields.ParseFromString(env.payload().value()));
    std::vector<hal::common::TestResult> results;
    for (int i = 0; i < fields.field_count(); ++i) {
        const auto& f = fields.field(i);
        EXPECT_EQ(f.number(), 2);
        hal::common::TestResult r;
        EXPECT_TRUE(r.ParseFromString(std::string(f.length_delimited())));
        results.push_back(r);
    }
    return results;
}

class HalServiceTest : public ::testing::Test {
protected:
    HalServiceTest() {
        auto adapter = std::make_unique<FakeAdapter>();
        fake_ = adapter.get();
        adapters_->register_adapter(std::move(adapter));
        int port = 0;
        grpc::ServerBuilder b;
        b.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port);
        b.RegisterService(&service_);
        server_ = b.BuildAndStart();
        stub_ = hal::HalService::NewStub(grpc::CreateChannel(
            "127.0.0.1:" + std::to_string(port), grpc::InsecureChannelCredentials()));
    }
    ~HalServiceTest() override { server_->Shutdown(std::chrono::system_clock::now()); }

    // A config as the SDK packs it; the adapters read it.
    static google::protobuf::Any config() {
        google::protobuf::Any any;
        any.set_type_url("type.googleapis.com/hal.modules.fake.Config");
        any.set_value("\x0a\x03hot");  // test_names: "hot"
        return any;
    }

    static std::chrono::system_clock::time_point soon() {
        return std::chrono::system_clock::now() + std::chrono::seconds(10);
    }

    // The test names of the first `n` envelopes of an event stream.
    std::vector<std::string> events(const hal::common::EventCondition& condition, int n) {
        hal::EventBasedRequest req;
        req.set_module_id("fake");
        req.mutable_common()->set_poll_interval_ms(20);
        *req.mutable_condition() = condition;
        *req.mutable_module_config() = config();
        grpc::ClientContext ctx;
        ctx.set_deadline(soon());
        auto stream = stub_->StartEventBased(&ctx, req);
        std::vector<std::string> names;
        hal::common::ResultEnvelope env;
        while (static_cast<int>(names.size()) < n && stream->Read(&env)) {
            for (const auto& r : results_of(env)) names.push_back(r.name());
        }
        ctx.TryCancel();
        stream->Finish();
        return names;
    }

    std::shared_ptr<AdapterRegistry> adapters_ = std::make_shared<AdapterRegistry>();
    ModuleRegistry modules_;
    FakeAdapter* fake_ = nullptr;
    hal_service::HalServiceImpl service_{adapters_, modules_};
    std::unique_ptr<grpc::Server> server_;
    std::unique_ptr<hal::HalService::Stub> stub_;
};

TEST_F(HalServiceTest, SingleShotPassesTheModuleConfig) {
    hal::SingleShotRequest req;
    req.set_module_id("fake");
    *req.mutable_module_config() = config();
    grpc::ClientContext ctx;
    hal::common::ResultEnvelope env;
    ASSERT_TRUE(stub_->RunSingleShot(&ctx, req, &env).ok());
    EXPECT_EQ(fake_->config(), config().SerializeAsString());
}

TEST_F(HalServiceTest, SingleShotReturnsEveryResult) {
    hal::SingleShotRequest req;
    req.set_module_id("fake");
    grpc::ClientContext ctx;
    hal::common::ResultEnvelope env;
    ASSERT_TRUE(stub_->RunSingleShot(&ctx, req, &env).ok());

    const auto results = results_of(env);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].name(), "cold");
    EXPECT_EQ(results[0].output().status(), hal::common::TEST_STATUS_PASS);
    EXPECT_EQ(results[1].name(), "hot");
    EXPECT_EQ(results[1].output().status(), hal::common::TEST_STATUS_FAIL);
    // The envelope sums them up.
    EXPECT_EQ(env.status(), hal::common::TEST_STATUS_FAIL);
    EXPECT_EQ(env.error_message(), "hot: did not pass");
}

TEST_F(HalServiceTest, StreamsPassTheModuleConfig) {
    hal::LongTermRequest lt;
    lt.set_module_id("fake");
    lt.mutable_common()->set_interval_ms(20);
    *lt.mutable_module_config() = config();
    hal::MonitoringRequest mon;
    mon.set_module_id("fake");
    mon.mutable_common()->set_interval_ms(20);
    *mon.mutable_module_config() = config();

    hal::common::ResultEnvelope env;
    {
        grpc::ClientContext ctx;
        ctx.set_deadline(soon());
        auto stream = stub_->StartLongTerm(&ctx, lt);
        ASSERT_TRUE(stream->Read(&env));
        EXPECT_EQ(fake_->config(), config().SerializeAsString());
        ctx.TryCancel();
        stream->Finish();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    fake_->run(0, {});
    grpc::ClientContext ctx;
    ctx.set_deadline(soon());
    auto stream = stub_->StartMonitoring(&ctx, mon);
    ASSERT_TRUE(stream->Read(&env));
    EXPECT_EQ(fake_->config(), config().SerializeAsString());
    ctx.TryCancel();
    stream->Finish();
}

TEST_F(HalServiceTest, EventsFollowTheCondition) {
    hal::common::EventCondition on_name;
    on_name.set_test_name("cold");
    on_name.set_expected_pass(true);
    EXPECT_EQ(events(on_name, 3), (std::vector<std::string>{"cold", "cold", "cold"}));
    EXPECT_EQ(fake_->config(), config().SerializeAsString());

    hal::common::EventCondition on_metric;
    on_metric.set_expression("temp_c < 50");
    EXPECT_EQ(events(on_metric, 2), (std::vector<std::string>{"cold", "cold"}));
}

TEST_F(HalServiceTest, AnUnreadableConditionIsRejected) {
    hal::EventBasedRequest req;
    req.set_module_id("fake");
    req.mutable_condition()->set_expression("temp is high");
    grpc::ClientContext ctx;
    ctx.set_deadline(soon());
    auto stream = stub_->StartEventBased(&ctx, req);
    hal::common::ResultEnvelope env;
    EXPECT_FALSE(stream->Read(&env));
    EXPECT_EQ(stream->Finish().error_code(), grpc::StatusCode::INVALID_ARGUMENT);
}

// A stream being read on its own thread until the service ends it.
struct OpenStream {
    grpc::ClientContext ctx;
    std::unique_ptr<Stream> reader;
    std::future<void> ended;

    void follow() {
        hal::common::ResultEnvelope env;
        ASSERT_TRUE(reader->Read(&env));  // the session is registered
        ended = std::async(std::launch::async, [this] {
            hal::common::ResultEnvelope e;
            while (reader->Read(&e)) {}
            reader->Finish();
        });
    }
    bool ends() { return ended.wait_for(std::chrono::seconds(3)) == std::future_status::ready; }
    ~OpenStream() {
        ctx.TryCancel();
        if (ended.valid()) ended.wait();
    }
};

TEST_F(HalServiceTest, StopEndsEveryStreamOfAModule) {
    hal::LongTermRequest req;
    req.set_module_id("fake");
    req.mutable_common()->set_interval_ms(20);
    hal::StopRequest stop;
    stop.set_module_id("fake");

    OpenStream first, second, third;
    for (auto* s : {&first, &second, &third}) {
        s->reader = stub_->StartLongTerm(&s->ctx, req);
        s->follow();
    }
    // One going away by itself leaves the others stoppable.
    second.ctx.TryCancel();
    ASSERT_TRUE(second.ends());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    grpc::ClientContext ctx;
    hal::StopResponse resp;
    ASSERT_TRUE(stub_->Stop(&ctx, stop, &resp).ok());
    EXPECT_TRUE(resp.accepted());
    EXPECT_TRUE(first.ends());
    EXPECT_TRUE(third.ends());
}

TEST_F(HalServiceTest, StopDoesNotWaitForTheNextTick) {
    hal::LongTermRequest lt;
    lt.set_module_id("fake");
    lt.mutable_common()->set_interval_ms(60000);
    hal::MonitoringRequest mon;
    mon.set_module_id("fake");
    mon.mutable_common()->set_interval_ms(60000);
    hal::EventBasedRequest ev;
    ev.set_module_id("fake");
    ev.mutable_common()->set_poll_interval_ms(60000);

    OpenStream first, second, third;
    first.reader = stub_->StartLongTerm(&first.ctx, lt);
    second.reader = stub_->StartMonitoring(&second.ctx, mon);
    third.reader = stub_->StartEventBased(&third.ctx, ev);
    for (auto* s : {&first, &second, &third}) s->follow();

    grpc::ClientContext ctx;
    hal::StopRequest stop;
    stop.set_module_id("fake");
    hal::StopResponse resp;
    ASSERT_TRUE(stub_->Stop(&ctx, stop, &resp).ok());
    EXPECT_TRUE(first.ends());
    EXPECT_TRUE(second.ends());
    EXPECT_TRUE(third.ends());
}

// The duration ends a stream also in the middle of an interval.
TEST_F(HalServiceTest, TheDurationIsNotStretchedToTheNextTick) {
    hal::LongTermRequest lt;
    lt.set_module_id("fake");
    lt.mutable_common()->set_interval_ms(60000);
    lt.mutable_common()->set_duration_ms(200);
    OpenStream s;
    s.reader = stub_->StartLongTerm(&s.ctx, lt);
    s.follow();
    EXPECT_TRUE(s.ends());
}

} // namespace
