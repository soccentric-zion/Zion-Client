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
        cfg.journalctl_path   = "true";  // not the journal of this machine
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

TEST(App, HelloCarriesTheBoardsNameAndModel) {
    FakeServer server;
    Board board(server);
    board.cfg.model_path = (board.dir / "model").string();
    // As the device tree has it, with the NUL at the end.
    std::ofstream(board.cfg.model_path) << std::string("ZynqMP KV260 revB\0", 18);
    Daemon daemon(board.cfg);

    ASSERT_TRUE(server.wait(has_hello));
    char name[256] = {};
    ASSERT_EQ(::gethostname(name, sizeof(name) - 1), 0);
    const auto hello = server.received().front().hello();
    EXPECT_STRNE(name, "");
    EXPECT_EQ(hello.hostname(), name);
    EXPECT_EQ(hello.model(), "ZynqMP KV260 revB");
}

// A machine without a device tree has no model to report.
TEST(App, HelloWithoutADeviceTreeHasNoModel) {
    FakeServer server;
    Board board(server);
    board.cfg.model_path = (board.dir / "none").string();
    Daemon daemon(board.cfg);

    ASSERT_TRUE(server.wait(has_hello));
    EXPECT_EQ(server.received().front().hello().model(), "");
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

// A lost network only shows when something is written, so an idle client writes
// often.
TEST(App, AnIdleClientKeepsWriting) {
    FakeServer server;
    Board board(server);
    Daemon daemon(board.cfg);
    EXPECT_TRUE(server.wait(
        [](const std::vector<ClientMessage>& msgs) {
            int reports = 0;
            for (const auto& m : msgs) reports += m.has_state_report();
            return reports >= 2;
        },
        std::chrono::seconds(25)));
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

// A journalctl that records its arguments, prints `dir`/entries and, like
// --follow, stays.  It also prints `dir`/more whenever that appears.
std::string fake_journalctl(const std::filesystem::path& dir) {
    const auto path = dir / "journalctl";
    std::ofstream(path) << "#!/bin/sh\n"
                        << "cd " << dir.string() << "\n"
                        << "echo \"$*\" >> args\n"
                        << "cat entries\n"
                        << "while :; do\n"
                        << "  if [ -f more ]; then cat more; rm more; fi\n"
                        << "  sleep 0.1\n"
                        << "done\n";
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    return path.string();
}

// One entry of `journalctl -o export`.
std::string entry(const std::string& cursor, const std::string& transport, int priority,
                  const std::string& identifier, const std::string& message) {
    std::string e = "__CURSOR=" + cursor + "\n__REALTIME_TIMESTAMP=1700000000123456\n" +
                    "_TRANSPORT=" + transport + "\nPRIORITY=" + std::to_string(priority) +
                    "\nSYSLOG_IDENTIFIER=" + identifier + "\n";
    if (message.find('\n') == std::string::npos) return e + "MESSAGE=" + message + "\n\n";
    e += "MESSAGE\n";  // a value with a newline is sent with its length
    for (int i = 0; i < 8; ++i) e += static_cast<char>((message.size() >> (8 * i)) & 0xff);
    return e + message + "\n\n";
}

std::vector<LogLine> log_lines(const std::vector<ClientMessage>& msgs) {
    std::vector<LogLine> lines;
    for (const auto& m : msgs)
        if (m.has_log_batch())
            for (const auto& l : m.log_batch().lines()) lines.push_back(l);
    return lines;
}

TEST(App, ShipsTheJournal) {
    FakeServer server;
    Board board(server);
    board.cfg.journalctl_path = fake_journalctl(board.dir);
    std::ofstream(board.dir / "entries")
        << entry("c1", "kernel", 3, "kernel", "bad thing")
        << entry("c2", "stdout", 4, "zion-client", "two\nlines")
        << entry("c3", "journal", 7, "sshd", "bad \xff byte");

    {
        Daemon daemon(board.cfg);
        std::vector<LogLine> lines;
        ASSERT_TRUE(server.wait([&](const std::vector<ClientMessage>& msgs) {
            return (lines = log_lines(msgs)).size() >= 3;
        }));
        EXPECT_EQ(lines[0].run_id(), "_system");
        EXPECT_EQ(lines[0].source(), "kernel");
        EXPECT_EQ(lines[0].level(), "error");
        EXPECT_EQ(lines[0].text(), "kernel: bad thing");
        EXPECT_EQ(lines[0].timestamp().seconds(), 1700000000);
        EXPECT_EQ(lines[0].timestamp().nanos(), 123456000);
        EXPECT_EQ(lines[1].source(), "client");
        EXPECT_EQ(lines[1].level(), "warn");
        EXPECT_EQ(lines[1].text(), "zion-client: two\nlines");
        EXPECT_EQ(lines[2].source(), "journald");
        EXPECT_EQ(lines[2].level(), "debug");
        EXPECT_EQ(lines[2].text(), "sshd: bad ? byte");
    }

    // A restart reads on from the last entry that was stored.
    std::filesystem::remove(board.dir / "args");
    Daemon daemon(board.cfg);
    std::string args;
    for (int i = 0; i < 50 && args.empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::ifstream in(board.dir / "args");
        std::getline(in, args);
    }
    EXPECT_NE(args.find("--follow"), std::string::npos) << args;
    EXPECT_NE(args.find("--after-cursor=c3"), std::string::npos) << args;
}

TEST(App, KeepsUnsentLogsAcrossARestart) {
    FakeServer server;  // never acknowledges
    Board board(server);
    board.cfg.journalctl_path = fake_journalctl(board.dir);
    for (const char* text : {"before", "after"}) {
        std::ofstream(board.dir / "entries") << entry(text, "journal", 6, "test", text);
        server.clear();
        Daemon daemon(board.cfg);
        ASSERT_TRUE(server.wait([&](const std::vector<ClientMessage>& msgs) {
            for (const auto& l : log_lines(msgs))
                if (l.text() == std::string("test: ") + text) return true;
            return false;
        }));
    }

    std::set<std::string> kept;
    std::set<int64_t> numbers;
    for (const auto& row : Spool(board.cfg.spool_path).fetch_unacked_logs()) {
        LogBatch batch;
        ASSERT_TRUE(batch.ParseFromArray(row.payload.data(), static_cast<int>(row.payload.size())));
        EXPECT_EQ(batch.batch_seq(), row.batch_seq);
        numbers.insert(row.batch_seq);
        for (const auto& l : batch.lines()) kept.insert(l.text());
    }
    EXPECT_EQ(kept, (std::set<std::string>{"test: before", "test: after"}));
    EXPECT_EQ(numbers.size(), 2u);
}

// Lines carry a run's id only while that run is going on.
TEST(App, LogsAfterARunBelongToNoRun) {
    FakeServer server;
    Board board(server);
    board.cfg.journalctl_path = fake_journalctl(board.dir);
    board.cfg.modules_yaml_path = (board.dir / "modules.yaml").string();
    std::ofstream(board.cfg.modules_yaml_path) << "modules:\n  - id: rpu\n";
    std::ofstream(board.dir / "entries") << "";
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));

    // Lets the journal grow by one line and returns the run id it was sent with.
    const auto run_id_of_line = [&](const std::string& text) {
        std::ofstream(board.dir / "new") << entry(text, "journal", 6, "test", text);
        std::filesystem::rename(board.dir / "new", board.dir / "more");
        std::string id = "not sent";
        server.wait([&](const std::vector<ClientMessage>& msgs) {
            for (const auto& l : log_lines(msgs))
                if (l.text() == "test: " + text) {
                    id = l.run_id();
                    return true;
                }
            return false;
        });
        return id;
    };

    ServerMessage msg;
    auto* configure = msg.mutable_configure_run();
    configure->set_run_id("run");
    configure->set_module_id("rpu");
    configure->set_mode(hal::common::LONG_TERM);
    server.send(msg);
    ServerMessage start;
    start.mutable_start_run()->set_run_id("run");
    server.send(start);
    ASSERT_TRUE(server.wait([](const std::vector<ClientMessage>& msgs) {
        for (const auto& m : msgs)
            if (m.has_result_batch()) return true;
        return false;
    }));
    EXPECT_EQ(run_id_of_line("during"), "run");

    ServerMessage stop;
    stop.mutable_stop_run()->set_run_id("run");
    server.send(stop);
    ASSERT_TRUE(server.wait([](const std::vector<ClientMessage>& msgs) {
        for (const auto& m : msgs)
            if (m.has_result_batch() && m.result_batch().terminal()) return true;
        return false;
    }));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(run_id_of_line("after"), "_system");
}

// The image's config is replaced by every update; the board's own settings and
// id, on the persistent partition, are not.
TEST(Config, TheBoardsOwnFileWins) {
    FakeServer server;
    Board board(server);
    const auto pst = board.dir / "pst", var = board.dir / "var";
    std::filesystem::create_directories(pst);
    std::ofstream(board.dir / "client.conf") << "server_address = \"192.168.1.100\"\n"
                                             << "server_port = 50051\n";
    const auto load = [&] {
        return config::ClientConfig::load((board.dir / "client.conf").string(), pst, var);
    };

    auto plain = load();
    ASSERT_TRUE(plain);
    EXPECT_EQ(plain->server_address, "192.168.1.100");

    std::ofstream(pst / "client.conf") << "server_address = \"10.0.0.7\"\n";
    auto own = load();
    ASSERT_TRUE(own);
    EXPECT_EQ(own->server_address, "10.0.0.7");
    EXPECT_EQ(own->server_port, 50051);

    // The id is made next to it, and stays.
    EXPECT_EQ(own->client_id_path, (pst / "client_id").string());
    EXPECT_TRUE(std::filesystem::exists(pst / "client_id"));
    EXPECT_EQ(load()->client_id, own->client_id);

    // A mistake in the board's file is not passed over.
    std::ofstream(pst / "client.conf") << "server_address = 10.0.0.7\n";
    EXPECT_FALSE(load());
}

TEST(Config, TheBoardKeepsTheIdItHad) {
    FakeServer server;
    Board board(server);
    const auto pst = board.dir / "pst", var = board.dir / "var";
    std::filesystem::create_directories(pst);
    std::filesystem::create_directories(var);
    std::ofstream(var / "client_id") << "old-id\n";
    std::ofstream(board.dir / "client.conf") << "server_address = \"h\"\n";

    auto cfg = config::ClientConfig::load((board.dir / "client.conf").string(), pst, var);
    ASSERT_TRUE(cfg);
    EXPECT_EQ(cfg->client_id, "old-id");
    std::string kept;
    std::ifstream(pst / "client_id") >> kept;
    EXPECT_EQ(kept, "old-id");

    // Without the persistent directory the id stays where it was.
    auto without = config::ClientConfig::load((board.dir / "client.conf").string(),
                                              board.dir / "none", var);
    ASSERT_TRUE(without);
    EXPECT_EQ(without->client_id_path, (var / "client_id").string());
    EXPECT_EQ(without->client_id, "old-id");
}

// A throwaway CA with a server and a client certificate, in `dir`.
void make_certificates(const std::filesystem::path& dir) {
    const std::string script =
        "cd " + dir.string() + " && exec 2>/dev/null &&"
        " openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=ca"
        "   -keyout ca.key -out ca.crt &&"
        " echo 'subjectAltName=IP:127.0.0.1' > san &&"
        " for who in server client; do"
        "   openssl req -newkey rsa:2048 -nodes -subj /CN=$who -keyout $who.key -out $who.csr &&"
        "   openssl x509 -req -in $who.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 1"
        "     -extfile san -out $who.crt || exit 1; done";
    ASSERT_EQ(std::system(script.c_str()), 0);
}

std::string contents(const std::filesystem::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The config names files; the server only lets in a client with a certificate.
TEST(App, ConnectsWithTheCertificateFiles) {
    char dir_template[] = "/tmp/zion-tls-XXXXXX";
    const std::filesystem::path certs = ::mkdtemp(dir_template);
    make_certificates(certs);
    grpc::SslServerCredentialsOptions ssl(
        GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY);
    ssl.pem_root_certs = contents(certs / "ca.crt");
    ssl.pem_key_cert_pairs.push_back(
        {contents(certs / "server.key"), contents(certs / "server.crt")});
    FakeServer server(grpc::SslServerCredentials(ssl));

    Board board(server);
    board.cfg.tls_ca   = (certs / "ca.crt").string();
    board.cfg.tls_cert = (certs / "client.crt").string();
    board.cfg.tls_key  = (certs / "client.key").string();
    {
        Daemon daemon(board.cfg);
        EXPECT_TRUE(server.wait(has_hello));
    }

    // A file that cannot be read never means going on without it.
    FakeServer plain;
    Board other(plain);
    other.cfg.tls_ca = (certs / "missing.crt").string();
    {
        Daemon daemon(other.cfg);
        EXPECT_FALSE(plain.wait(has_hello, std::chrono::seconds(2)));
    }
    std::filesystem::remove_all(certs);
}

// The lines of the configured files as the server got them.  A batch that is
// sent again after a restart counts once.
std::multiset<std::string> file_lines(const std::vector<ClientMessage>& msgs) {
    std::map<int64_t, const LogBatch*> batches;
    for (const auto& m : msgs)
        if (m.has_log_batch()) batches[m.log_batch().batch_seq()] = &m.log_batch();
    std::multiset<std::string> lines;
    for (const auto& [seq, batch] : batches)
        for (const auto& l : batch->lines())
            if (l.source() == "file") lines.insert(l.text());
    return lines;
}

// Exactly `expected`, also a little later.
void expect_file_lines(FakeServer& server, const std::multiset<std::string>& expected) {
    server.wait([&](const std::vector<ClientMessage>& msgs) {
        return file_lines(msgs).size() >= expected.size();
    }, std::chrono::seconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    EXPECT_EQ(file_lines(server.received()), expected);
}

void append(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path, std::ios::app) << text;
}

TEST(App, ReadsNewLinesOfTheConfiguredFiles) {
    FakeServer server;
    Board board(server);
    const auto log = board.dir / "app.log", later = board.dir / "later.log";
    append(log, "from before the client\n");
    board.cfg.log_paths = {log.string(), later.string()};
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    append(log, "one\nhalf");
    append(later, "a new file is read from its start\n");
    expect_file_lines(server, {"app.log: one", "later.log: a new file is read from its start"});
    append(log, " done\n");
    expect_file_lines(server, {"app.log: one", "later.log: a new file is read from its start",
                               "app.log: half done"});
}

TEST(App, FollowsARotatedFile) {
    FakeServer server;
    Board board(server);
    const auto log = board.dir / "app.log";
    append(log, "");
    board.cfg.log_paths = {log.string()};
    Daemon daemon(board.cfg);
    ASSERT_TRUE(server.wait(has_hello));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    append(log, "one\n");
    expect_file_lines(server, {"app.log: one"});
    // Renamed and started anew; the writer still adds to the old one first.
    std::filesystem::rename(log, board.dir / "app.log.1");
    append(log, "");
    append(board.dir / "app.log.1", "two\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    append(log, "three\n");
    expect_file_lines(server, {"app.log: one", "app.log: two", "app.log: three"});
    // Emptied in place.
    std::ofstream(log, std::ios::trunc) << "4\n";
    expect_file_lines(server, {"app.log: one", "app.log: two", "app.log: three", "app.log: 4"});
}

TEST(App, GoesOnWhereItWasAfterARestart) {
    FakeServer server;  // never acknowledges, so old batches come again
    Board board(server);
    const auto log = board.dir / "app.log";
    append(log, "from before the client\n");
    board.cfg.log_paths = {log.string()};
    const auto run_once = [&](const std::multiset<std::string>& expected) {
        server.clear();
        Daemon daemon(board.cfg);
        ASSERT_TRUE(server.wait(has_hello));
        expect_file_lines(server, expected);
    };

    run_once({});
    append(log, "written while down\n");
    run_once({"app.log: written while down"});

    append(log, "before the rotation\n");
    std::filesystem::rename(log, board.dir / "app.log.1");
    append(log, "after the rotation\n");
    run_once({"app.log: written while down", "app.log: before the rotation",
              "app.log: after the rotation"});
}

TEST(Config, TheBoardIdIsReadableOnlyByTheClient) {
    namespace fs = std::filesystem;
    FakeServer server;
    Board board(server);
    const auto pst = board.dir / "pst", var = board.dir / "var";
    fs::create_directories(pst);
    fs::create_directories(var);
    std::ofstream(board.dir / "client.conf") << "server_address = \"h\"\n";
    const auto load = [&] {
        return config::ClientConfig::load((board.dir / "client.conf").string(), pst, var);
    };
    const auto mode = [](const fs::path& p) { return fs::status(p).permissions(); };
    const auto owner_only = fs::perms::owner_read | fs::perms::owner_write;

    ASSERT_TRUE(load());  // a new id
    EXPECT_EQ(mode(pst / "client_id"), owner_only);

    // A file an older client wrote.
    fs::permissions(pst / "client_id", owner_only | fs::perms::group_read | fs::perms::others_read);
    ASSERT_TRUE(load());
    EXPECT_EQ(mode(pst / "client_id"), owner_only);

    // One moved over from the state directory, and the one left behind.
    fs::remove(pst / "client_id");
    std::ofstream(var / "client_id") << "old-id\n";
    fs::permissions(var / "client_id", owner_only | fs::perms::group_read | fs::perms::others_read);
    ASSERT_TRUE(load());
    EXPECT_EQ(mode(pst / "client_id"), owner_only);
    EXPECT_EQ(mode(var / "client_id"), owner_only);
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
