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
    // Attempts at 0, 1 and 3 s are refused at once; then comes the 4 s wait.
    std::this_thread::sleep_for(std::chrono::milliseconds(4500));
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

// "Connected" means the server answered, not that a call was started.
TEST(Stream, NotConnectedUntilTheServerAnswers) {
    uint16_t closed_port;
    { SilentServer s; closed_port = s.port; }
    SilentServer silent;
    for (const uint16_t port : {closed_port, silent.port}) {
        StreamClient stream(to_port(port), [](const acadia::stream::ServerMessage&) {});
        std::atomic<bool> connected{false};
        stream.set_on_connected([&](const StreamWriteFn&) { connected = true; });
        stream.start();
        for (int i = 0; i < 200; ++i) {
            if (stream.is_connected()) connected = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_FALSE(connected.load()) << "port " << port;
    }
}
