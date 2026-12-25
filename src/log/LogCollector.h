#pragma once
// log/LogCollector.h — collects kernel, journald, and application logs,
// batches them, spools them, and ships via the bidi stream.

#include "log/FileTail.h"
#include "spool/Spool.h"
#include "stream/StreamClient.h"

#include <sys/types.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zion::client {

struct LogCollectorConfig {
    std::vector<std::string> extra_paths;  // additional files to tail
    std::string offsets_path;  // remembers how far they were read
    std::string journalctl_path{"journalctl"};
    std::string cursor_path;  // remembers how far the journal was read
    // The run that lines read now belong to; "_system" when there is none.
    std::function<std::string()> run_id;
    size_t      batch_max_lines = 256;
    int         flush_interval_ms = 1000;
};

class LogCollector {
public:
    LogCollector(Spool& spool, StreamClient& stream, LogCollectorConfig cfg);
    ~LogCollector();

    LogCollector(const LogCollector&)            = delete;
    LogCollector& operator=(const LogCollector&) = delete;

    void start();
    void stop();

private:
    struct Line {
        std::string text;
        std::string source;  // "kernel", "journald", "client", "file"
        std::string level;
        int64_t     time_us = 0;
    };

    void collect_loop();
    // Starts `journalctl --follow`; returns the read end of its output, or -1.
    int  open_journal(pid_t& child);
    // Takes every whole entry off the front of `buffer`.
    void parse(std::string& buffer);
    void ship_pending();
    void add_file_line(const std::string& file, const std::string& text);
    void open_files();
    // Writes down how far the journal and the files have been shipped.
    void save_positions();

    Spool&              spool_;
    StreamClient&       stream_;
    LogCollectorConfig  cfg_;
    std::atomic<bool>   running_{false};
    std::thread         thread_;
    std::vector<Line>   pending_;
    std::string         cursor_;  // of the newest entry read
    std::vector<std::unique_ptr<FileTail>> files_;
    std::string         saved_offsets_;  // as last written
};

} // namespace zion::client
