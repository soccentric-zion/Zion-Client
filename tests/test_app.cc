// The whole daemon (App) against a fake server.
#include "app.h"
#include "client_service.pb.h"
#include "config/os_release.h"
#include "fake_server.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <thread>
#include <unistd.h>

using namespace zion::client;
using namespace acadia::stream;

namespace {

// A scratch directory and the config of a client that talks to `server`.
struct Board {
    std::filesystem::path dir;
    config::ClientConfig cfg;

    explicit Board(const FakeServer& server) {
        static int n = 0;
        dir = std::filesystem::temp_directory_path() /
              ("zion-app-" + std::to_string(::getpid()) + "-" + std::to_string(n++));
        std::filesystem::create_directories(dir);
        cfg.server_address    = "127.0.0.1";
        cfg.server_port       = static_cast<uint16_t>(server.port());
        cfg.hal_service_bind  = "127.0.0.1";
        cfg.hal_service_port  = 0;
        cfg.client_id         = "test-board";
        cfg.spool_path        = (dir / "spool.db").string();
        cfg.modules_yaml_path = "";
    }
    ~Board() { std::filesystem::remove_all(dir); }
};

// The daemon, running on its own thread until the end of the test.
struct Daemon {
    App app;
    std::atomic<bool> shutdown{false};
    std::thread thread;

    explicit Daemon(const config::ClientConfig& cfg) : app(cfg) {
        EXPECT_TRUE(app.init());
        thread = std::thread([this] { app.run(shutdown); });
    }
    ~Daemon() {
        shutdown.store(true);
        thread.join();
    }
};

auto has_hello = [](const std::vector<ClientMessage>& msgs) {
    for (const auto& m : msgs)
        if (m.has_hello()) return true;
    return false;
};

TEST(App, HelloCarriesOsAndHalVersions) {
    FakeServer server;
    Board board(server);
    Daemon daemon(board.cfg);

    ASSERT_TRUE(server.wait(has_hello));
    for (const auto& m : server.received()) {
        if (!m.has_hello()) continue;
        EXPECT_FALSE(m.hello().os_version().empty());
        EXPECT_EQ(m.hello().os_version(), config::read_os_version());
        EXPECT_EQ(m.hello().hal_version(), "1.0");
    }
}

// An idle client writes nothing, so only the read side can tell that the server
// went away.
TEST(App, ReconnectsAsSoonAsTheServerGoesAway) {
    FakeServer server;
    Board board(server);
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    server.stop();
    server.clear();
    server.start();

    EXPECT_TRUE(server.wait(has_hello, std::chrono::seconds(6)));
}

// Far more than the client ever held in one query, results and logs alike.
TEST(App, ResendsEverythingUnsentOnEveryConnect) {
    FakeServer server;
    Board board(server);
    {
        Spool spool(board.cfg.spool_path);
        for (int i = 1; i <= 300; ++i) {
            TestResultBatch batch;
            batch.set_run_id("old-run");
            batch.set_batch_seq(i);
            const auto bytes = batch.SerializeAsString();
            spool.insert_batch("old-run", i, Bytes(bytes.begin(), bytes.end()));
        }
        for (int i = 1; i <= 200; ++i) {
            LogBatch batch;
            batch.set_run_id("_system");
            batch.set_batch_seq(i);
            const auto bytes = batch.SerializeAsString();
            spool.insert_log("_system", i, Bytes(bytes.begin(), bytes.end()));
        }
    }
    auto all_of_it = [](const std::vector<ClientMessage>& msgs) {
        std::set<int64_t> results, logs;
        for (const auto& m : msgs) {
            if (m.has_result_batch()) results.insert(m.result_batch().batch_seq());
            if (m.has_log_batch()) logs.insert(m.log_batch().batch_seq());
        }
        return results.size() == 300 && logs.size() == 200;
    };

    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(all_of_it));
    EXPECT_TRUE(server.received().front().has_hello());

    // Nothing was acked, so the next connection gets the same again.
    server.stop();
    server.clear();
    server.start();
    ASSERT_TRUE(server.wait(all_of_it));
    EXPECT_TRUE(server.received().front().has_hello());
}

TEST(App, RefusesModulesItCannotRun) {
    FakeServer server;
    Board board(server);
    board.cfg.modules_yaml_path = (board.dir / "modules.yaml").string();
    std::ofstream(board.cfg.modules_yaml_path)
        << "modules:\n  - id: accelerometer\n  - id: cpu\n";
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));

    for (const char* module : {"warp_drive", "accelerometer", "cpu"}) {
        ServerMessage msg;
        auto* configure = msg.mutable_configure_run();
        configure->set_run_id(module);
        configure->set_module_id(module);
        configure->set_mode(hal::common::SINGLE_SHOT);
        server.send(msg);
    }

    std::map<std::string, ConfigureAck> acks;
    ASSERT_TRUE(server.wait([&](const std::vector<ClientMessage>& msgs) {
        for (const auto& m : msgs)
            if (m.has_configure_ack()) acks[m.configure_ack().run_id()] = m.configure_ack();
        return acks.size() == 3;
    }));
    EXPECT_FALSE(acks["warp_drive"].ok());
    EXPECT_EQ(acks["warp_drive"].error(), "unknown module: warp_drive");
    EXPECT_EQ(acks["warp_drive"].field(), "module_id");
    EXPECT_FALSE(acks["accelerometer"].ok());
    EXPECT_EQ(acks["accelerometer"].error(),
              "module accelerometer cannot be tested yet: there is no test code for it");
    EXPECT_TRUE(acks["cpu"].ok());
    EXPECT_TRUE(acks["cpu"].error().empty());
}

// A run of one test of `module`, asked for by the server, returns that test.
void expect_runs(const std::string& module, const std::string& test) {
    FakeServer server;
    Board board(server);
    board.cfg.modules_yaml_path = (board.dir / "modules.yaml").string();
    std::ofstream(board.cfg.modules_yaml_path) << "modules:\n  - id: " << module << "\n";
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));

    ServerMessage msg;
    auto* configure = msg.mutable_configure_run();
    configure->set_run_id("run");
    configure->set_module_id(module);
    configure->set_mode(hal::common::SINGLE_SHOT);
    // The module's Config with test_names = [test].
    configure->mutable_module_config()->set_value(
        std::string("\x0a") + static_cast<char>(test.size()) + test);
    server.send(msg);
    ServerMessage start;
    start.mutable_start_run()->set_run_id("run");
    server.send(start);

    TestResultBatch batch;
    ASSERT_TRUE(server.wait([&](const std::vector<ClientMessage>& msgs) {
        for (const auto& m : msgs) {
            if (m.has_configure_ack() && !m.configure_ack().ok()) return true;
            if (m.has_result_batch()) batch = m.result_batch();
        }
        return batch.terminal();
    }));
    ASSERT_EQ(batch.samples_size(), 1) << "the run was refused";
    hal::common::TestResult result;
    ASSERT_TRUE(batch.samples(0).payload().UnpackTo(&result));
    EXPECT_EQ(result.module_id(), module);
    EXPECT_EQ(result.name(), test);
    EXPECT_NE(result.output().status(), hal::common::TEST_STATUS_UNSPECIFIED);
}

TEST(App, CanBusAdapterRunsTheHalTests) {
    expect_runs("can_bus", "testCanInterfacePresence");
}

TEST(App, RpuAdapterRunsTheHalTests) {
    expect_runs("rpu", "testRpuRemoteprocPresence");
}

TEST(App, FpgaFabricAdapterRunsTheHalTests) {
    expect_runs("fpga_fabric", "testFpgaManagerPresence");
}

// The daemon runs as `zion`, which cannot create a directory in /run itself.
TEST(App, ServiceUnitCreatesTheStatusSocketDirectory) {
    std::set<std::string> created;
    std::ifstream unit(ZION_UNIT_FILE);
    for (std::string line; std::getline(unit, line);)
        if (line.rfind("RuntimeDirectory=", 0) == 0) created.insert("/run/" + line.substr(17));
    EXPECT_EQ(created.count(std::filesystem::path(kDiagSocketPath).parent_path().string()), 1u)
        << kDiagSocketPath;
}

// A killed daemon leaves its runs marked as going on; nothing runs them now.
TEST(App, ReportsRunsFromBeforeARestartAsFailed) {
    FakeServer server;
    Board board(server);
    {
        Spool spool(board.cfg.spool_path);
        spool.upsert_run_state("running", RUNNING, 3);
        spool.upsert_run_state("paused", PAUSED, 1);
        spool.upsert_run_state("configured", CONFIGURED, 0);
        // Finished, with a result still to be delivered.
        spool.upsert_run_state("done", COMPLETED, 1);
        TestResultBatch batch;
        batch.set_run_id("done");
        batch.set_batch_seq(1);
        const auto bytes = batch.SerializeAsString();
        spool.insert_batch("done", 1, Bytes(bytes.begin(), bytes.end()));
    }
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));

    std::map<std::string, RunState> states;
    const auto received = server.received();
    for (const auto& run : received.front().hello().runs())
        states[run.run_id()] = run.state();
    EXPECT_EQ(states, (std::map<std::string, RunState>{{"running", FAILED},
                                                       {"paused", FAILED},
                                                       {"configured", FAILED},
                                                       {"done", COMPLETED}}));
}

// A client whose config says nothing about modules finds the installed list.
TEST(App, FreshClientListsTheInstalledModules) {
    const char* stage = std::getenv("ZION_STAGE");
    ASSERT_NE(stage, nullptr) << "run through ctest";

    FakeServer server;
    Board board(server);
    const auto conf = board.dir / "client.conf";
    std::ofstream(conf) << "server_address = \"127.0.0.1\"\n"
                        << "client_id_path = \"" << (board.dir / "id").string() << "\"\n";
    auto cfg = config::ClientConfig::load(conf.string());
    ASSERT_TRUE(cfg);

    ModuleRegistry modules;
    ASSERT_NO_THROW(modules.load(stage + cfg->modules_yaml_path));
    EXPECT_GE(modules.all().size(), 53u);
    EXPECT_TRUE(modules.known("gpio"));
}

} // namespace
