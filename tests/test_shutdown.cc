// stop() must return at once: systemd waits 90 s for a daemon that does not end,
// and with it every shutdown of the board.
#include "janitor/Janitor.h"
#include "client_service.pb.h"
#include "spool/Spool.h"
#include "stream/StreamClient.h"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

using namespace zion::client;
using Clock = std::chrono::steady_clock;

namespace {

double seconds_to_stop(const std::function<void()>& stop) {
    const auto t0 = Clock::now();
    stop();
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

// A server that accepts the TCP connection (the kernel does) and never answers.
struct SilentServer {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    uint16_t port = 0;
    SilentServer() {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t n = sizeof(a);
        EXPECT_EQ(::bind(fd, reinterpret_cast<sockaddr*>(&a), n), 0);
        EXPECT_EQ(::listen(fd, 8), 0);
        EXPECT_EQ(::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n), 0);
        port = ntohs(a.sin_port);
    }
    ~SilentServer() { ::close(fd); }
};

StreamClientConfig to_port(uint16_t port) {
    StreamClientConfig c;
    c.server_address = "127.0.0.1";
    c.server_port = port;
    return c;
}

}  // namespace

TEST(Shutdown, SilentServerDoesNotHoldTheStream) {
    SilentServer server;
    StreamClient stream(to_port(server.port), [](const acadia::stream::ServerMessage&) {});
    stream.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_LT(seconds_to_stop([&] { stream.stop(); }), 2.0);
}

TEST(Shutdown, WaitBetweenAttemptsIsInterrupted) {
    uint16_t closed_port;
    { SilentServer s; closed_port = s.port; }
    StreamClient stream(to_port(closed_port), [](const acadia::stream::ServerMessage&) {});
    stream.start();
    // A refused connection shows at the first write. Three failures lead to the 4 s wait.
    int lost = 0;
    for (int i = 0; i < 200 && lost < 3; ++i) {
        if (stream.is_connected()) {
            stream.send({});
            for (int k = 0; k < 40 && stream.is_connected(); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (!stream.is_connected()) ++lost;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    ASSERT_EQ(lost, 3);
    EXPECT_LT(seconds_to_stop([&] { stream.stop(); }), 0.5);
}

TEST(Shutdown, JanitorDoesNotWaitForItsNextSweep) {
    const auto dir = std::filesystem::temp_directory_path() / ("zion-shutdown-" + std::to_string(::getpid()));
    std::filesystem::create_directories(dir);
    {
        Spool spool((dir / "spool.db").string(), 1 << 20, 1 << 20);
        StreamClient stream(to_port(1), [](const acadia::stream::ServerMessage&) {});
        Janitor janitor(spool, stream, JanitorConfig{});
        janitor.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        EXPECT_LT(seconds_to_stop([&] { janitor.stop(); }), 0.5);
    }
    std::filesystem::remove_all(dir);
}
