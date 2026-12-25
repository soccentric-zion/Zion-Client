#pragma once
// janitor/Janitor.h — periodic spool maintenance: purge acked rows older than
// retention window, log spool eviction, and state report emission.

#include "spool/Spool.h"
#include "stream/StreamClient.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

namespace zion::client {

struct JanitorConfig {
    std::chrono::hours  retention{24};
    // Also how often the state report goes out.  A cable that was pulled only
    // shows when something is written, so this bounds how long that takes.
    std::chrono::seconds sweep_interval{10};
    std::string         board_id;
};

class Janitor {
public:
    Janitor(Spool& spool, StreamClient& stream, JanitorConfig cfg);
    ~Janitor();

    void start();
    void stop();

private:
    void janitor_loop();
    void sweep();

    Spool&          spool_;
    StreamClient&   stream_;
    JanitorConfig   cfg_;
    std::atomic<bool> running_{false};
    std::thread       thread_;
    std::mutex              stop_mtx_;
    std::condition_variable stop_cv_;  // wakes the loop, a sweep can be minutes away
};

} // namespace zion::client
