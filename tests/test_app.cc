// The whole daemon (App) against a fake server.
#include "app.h"
#include "client_service.pb.h"
#include "config/os_release.h"
#include "fake_server.h"

#include <gtest/gtest.h>

#include <atomic>
#include <filesystem>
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

} // namespace
