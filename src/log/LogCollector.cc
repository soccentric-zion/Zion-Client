#include "log/LogCollector.h"

#include "client_service.pb.h"

#include <spdlog/spdlog.h>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>

using namespace acadia::stream;

namespace zion::client {

namespace {

constexpr size_t kMaxLineBytes = 4096;  // keeps a batch well under gRPC's limit

// journal text may hold any bytes; a proto string must be UTF-8.
std::string utf8(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = in[i];
        const size_t n = c < 0x80 ? 1 : (c >= 0xc2 && c <= 0xdf) ? 2
                       : (c >= 0xe0 && c <= 0xef) ? 3 : (c >= 0xf0 && c <= 0xf4) ? 4 : 0;
        bool good = n > 0 && i + n <= in.size();
        for (size_t k = 1; good && k < n; ++k)
            good = (static_cast<unsigned char>(in[i + k]) & 0xc0) == 0x80;
        if (good && n > 2) {  // overlong forms, surrogates, beyond U+10FFFF
            const unsigned char d = in[i + 1];
            good = !((c == 0xe0 && d < 0xa0) || (c == 0xed && d > 0x9f) ||
                     (c == 0xf0 && d < 0x90) || (c == 0xf4 && d > 0x8f));
        }
        if (good) {
            out.append(in, i, n);
            i += n;
        } else {
            out += '?';
            ++i;
        }
    }
    return out;
}

const char* level_of(const std::string& priority) {
    if (priority.size() != 1 || priority[0] < '0' || priority[0] > '7') return "info";
    if (priority[0] <= '3') return "error";
    if (priority[0] == '4') return "warn";
    return priority[0] == '7' ? "debug" : "info";
}

} // namespace

// ---------------------------------------------------------------------------
// ctor / dtor
// ---------------------------------------------------------------------------

LogCollector::LogCollector(Spool& spool, StreamClient& stream,
                             LogCollectorConfig cfg)
    : spool_(spool), stream_(stream), cfg_(std::move(cfg)) {}

LogCollector::~LogCollector() {
    stop();
}

void LogCollector::start() {
    running_.store(true);
    thread_ = std::thread([this]{ collect_loop(); });
}

void LogCollector::stop() {
    running_.store(false);
    if (thread_.joinable()) thread_.join();
}

// ---------------------------------------------------------------------------
// Collect loop — follow the journal, ship what came in once per interval
// ---------------------------------------------------------------------------

void LogCollector::collect_loop() {
    using clock = std::chrono::steady_clock;
    const auto interval = std::chrono::milliseconds(cfg_.flush_interval_ms);
    auto next_flush = clock::now() + interval;
    auto next_open  = clock::now();

    if (!cfg_.cursor_path.empty()) std::getline(std::ifstream(cfg_.cursor_path) >> std::ws, cursor_);

    pid_t child = -1;
    int fd = -1;
    bool used_cursor = false;
    bool got_output  = false;
    std::string buffer;

    open_files();

    while (running_.load()) {
        if (fd < 0 && clock::now() >= next_open) {
            used_cursor = !cursor_.empty();
            got_output  = false;
            buffer.clear();
            fd = open_journal(child);
            next_open = clock::now() + std::chrono::seconds(10);
        }

        if (fd >= 0) {
            pollfd wait{fd, POLLIN, 0};
            if (::poll(&wait, 1, 100) > 0) {
                char chunk[65536];
                const ssize_t n = ::read(fd, chunk, sizeof(chunk));
                if (n > 0) {
                    got_output = true;
                    buffer.append(chunk, static_cast<size_t>(n));
                    parse(buffer);
                } else if (n == 0 || errno != EINTR) {
                    ::close(fd);
                    fd = -1;
                    ::waitpid(child, nullptr, 0);
                    // A cursor the journal no longer knows ends journalctl at once.
                    if (used_cursor && !got_output) cursor_.clear();
                    spdlog::debug("log: journalctl ended, starting it again");
                }
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        for (auto& file : files_)
            file->read([&](const std::string& text) { add_file_line(file->path(), text); });

        if (clock::now() >= next_flush || pending_.size() >= cfg_.batch_max_lines) {
            ship_pending();
            if (pending_.empty()) save_positions();  // a new file, with no line yet
            next_flush = clock::now() + interval;
        }
    }

    ship_pending();
    if (fd >= 0) {
        ::close(fd);
        ::kill(child, SIGKILL);  // it only reads
        ::waitpid(child, nullptr, 0);
    }
}

// "inode offset path" per line.
void LogCollector::open_files() {
    std::map<std::string, FilePosition> saved;
    std::ifstream in(cfg_.offsets_path);
    FilePosition at;
    for (std::string path; in >> at.inode >> at.offset && std::getline(in >> std::ws, path);)
        saved[path] = at;
    for (const auto& path : cfg_.extra_paths)
        files_.push_back(std::make_unique<FileTail>(path, saved[path]));
    save_positions();  // lines written from now on are new, also after a restart
}

void LogCollector::add_file_line(const std::string& file, const std::string& text) {
    using namespace std::chrono;
    Line line;
    line.text    = utf8(file.substr(file.find_last_of('/') + 1) + ": " + text);
    line.source  = "file";
    line.level   = "info";
    line.time_us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    pending_.push_back(std::move(line));
    if (pending_.size() >= cfg_.batch_max_lines) ship_pending();
}

void LogCollector::save_positions() {
    const auto replace = [](const std::string& path, const std::string& content) {
        const std::string tmp = path + ".tmp";
        std::ofstream(tmp, std::ios::trunc) << content;
        std::rename(tmp.c_str(), path.c_str());
    };
    if (!cursor_.empty() && !cfg_.cursor_path.empty()) replace(cfg_.cursor_path, cursor_ + '\n');

    std::string offsets;
    for (const auto& file : files_) {
        const FilePosition at = file->position();
        if (at.inode != 0)
            offsets += std::to_string(at.inode) + ' ' + std::to_string(at.offset) + ' ' +
                       file->path() + '\n';
    }
    if (offsets != saved_offsets_ && !cfg_.offsets_path.empty()) {
        replace(cfg_.offsets_path, offsets);
        saved_offsets_ = offsets;
    }
}

int LogCollector::open_journal(pid_t& child) {
    int out[2];
    if (::pipe2(out, O_CLOEXEC) != 0) return -1;

    std::vector<std::string> args{cfg_.journalctl_path, "--follow", "--quiet", "--output=export"};
    if (cursor_.empty()) {
        args.push_back("--lines=1000");  // first start: what led up to it
    } else {
        args.push_back("--after-cursor=" + cursor_);
        args.push_back("--no-tail");
    }
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
    const int rc = ::posix_spawnp(&child, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    ::close(out[1]);
    if (rc != 0) {
        ::close(out[0]);
        spdlog::warn("log: cannot run {}: {}", cfg_.journalctl_path, std::strerror(rc));
        return -1;
    }
    return out[0];
}

// The export format: "NAME=value\n" per field, or "NAME\n", the length as 8
// bytes and the value for one that is not plain text; an empty line ends an entry.
void LogCollector::parse(std::string& buffer) {
    size_t done = 0;  // bytes of whole entries
    std::map<std::string, std::string> entry;
    size_t pos = 0;
    while (pos < buffer.size()) {
        const size_t eol = buffer.find('\n', pos);
        if (eol == std::string::npos) break;
        if (eol == pos) {  // end of an entry
            done = ++pos;
            if (const auto message = entry.find("MESSAGE"); message != entry.end()) {
                Line line;
                std::string text = message->second.substr(0, kMaxLineBytes);
                const std::string& who = entry["SYSLOG_IDENTIFIER"];
                line.text   = utf8(who.empty() ? text : who + ": " + text);
                line.source = entry["_TRANSPORT"] == "kernel" ? "kernel"
                              : who == "zion-client"          ? "client"
                                                              : "journald";
                line.level   = level_of(entry["PRIORITY"]);
                line.time_us = std::strtoll(entry["__REALTIME_TIMESTAMP"].c_str(), nullptr, 10);
                pending_.push_back(std::move(line));
            }
            if (!entry["__CURSOR"].empty()) cursor_ = entry["__CURSOR"];
            entry.clear();
            if (pending_.size() >= cfg_.batch_max_lines) ship_pending();
            continue;
        }
        const std::string field = buffer.substr(pos, eol - pos);
        const size_t equals = field.find('=');
        if (equals != std::string::npos) {
            entry[field.substr(0, equals)] = field.substr(equals + 1);
            pos = eol + 1;
            continue;
        }
        if (buffer.size() < eol + 9) break;
        uint64_t size = 0;
        for (int i = 7; i >= 0; --i)
            size = (size << 8) | static_cast<unsigned char>(buffer[eol + 1 + i]);
        if (buffer.size() - (eol + 9) <= size) break;  // the value and its newline
        entry[field] = buffer.substr(eol + 9, size);
        pos = eol + 9 + size + 1;
    }
    buffer.erase(0, done);
}

// ---------------------------------------------------------------------------
// Ship a batch to spool + stream
// ---------------------------------------------------------------------------

void LogCollector::ship_pending() {
    if (pending_.empty()) return;
    if (spool_.log_spool_full()) {
        spool_.evict_oldest_logs(pending_.size());
    }

    const std::string run_id = cfg_.run_id ? cfg_.run_id() : "_system";
    LogBatch batch;
    batch.set_run_id(run_id);
    const int64_t seq = spool_.next_log_seq();
    batch.set_batch_seq(seq);

    for (const auto& line : pending_) {
        auto* l = batch.add_lines();
        l->set_run_id(run_id);
        l->set_source(line.source);
        l->mutable_timestamp()->set_seconds(line.time_us / 1'000'000);
        l->mutable_timestamp()->set_nanos(static_cast<int32_t>(line.time_us % 1'000'000 * 1000));
        l->set_level(line.level);
        l->set_text(line.text);
    }
    pending_.clear();

    // Spool
    Bytes bytes(batch.ByteSizeLong());
    batch.SerializeToArray(bytes.data(), static_cast<int>(bytes.size()));
    const bool stored = spool_.insert_log(run_id, seq, bytes);
    // Only now may a restart skip these lines.
    if (stored) save_positions();

    // Ship live
    ClientMessage msg;
    *msg.mutable_log_batch() = std::move(batch);
    stream_.send(std::move(msg));
}

} // namespace zion::client
