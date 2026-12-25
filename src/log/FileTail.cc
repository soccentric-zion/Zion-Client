#include "log/FileTail.h"

#include <spdlog/spdlog.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <filesystem>

namespace zion::client {

namespace {

constexpr size_t kChunk   = 65536;
constexpr size_t kMaxLine = 4096;  // a longer line is handed over in pieces

// The file in the directory of `path` with this inode: where a rotation put it.
std::string renamed(const std::string& path, ino_t inode) {
    std::error_code ec;
    auto dir = std::filesystem::path(path).parent_path();
    if (dir.empty()) dir = ".";
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        struct stat st{};
        if (::stat(it->path().c_str(), &st) == 0 && st.st_ino == inode) return it->path().string();
    }
    return {};
}

} // namespace

FileTail::FileTail(std::string path, FilePosition saved)
    : path_(std::move(path)), pos_(saved) {
    struct stat st{};
    const bool exists = ::stat(path_.c_str(), &st) == 0;
    if (pos_.inode == 0) {
        if (exists) pos_ = {st.st_ino, st.st_size};
    } else if (!exists || st.st_ino != pos_.inode) {
        // Rotated while we were not running: first the rest of the old file.
        const std::string old = renamed(path_, pos_.inode);
        if (!old.empty()) open(old, pos_.offset);
    }
}

FileTail::~FileTail() { close(); }

bool FileTail::open(const std::string& file, int64_t offset) {
    fd_ = ::open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd_ < 0) {
        if (errno != ENOENT && !warned_) {
            spdlog::warn("log: cannot read {}: {}", file, std::strerror(errno));
            warned_ = true;
        }
        return false;
    }
    struct stat st{};
    if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode)) {
        close();
        return false;
    }
    pos_ = {st.st_ino, offset};
    return true;
}

void FileTail::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

void FileTail::read(const std::function<void(const std::string&)>& line) {
    struct stat now{};
    const bool exists = ::stat(path_.c_str(), &now) == 0;
    if (fd_ < 0) {
        if (!exists || !open(path_, now.st_ino == pos_.inode ? pos_.offset : 0)) return;
    }

    struct stat st{};
    if (::fstat(fd_, &st) != 0) return close();
    if (st.st_size < pos_.offset) pos_.offset = 0;  // emptied in place

    // A new file has taken the name and the writer has moved on to it.
    const bool replaced = exists && now.st_ino != st.st_ino && now.st_size > 0;

    char chunk[kChunk];
    const ssize_t n = ::pread(fd_, chunk, sizeof(chunk), pos_.offset);
    if (n < 0) return;
    const std::string data(chunk, static_cast<size_t>(n));
    const bool last = replaced && pos_.offset + n >= st.st_size;  // of the old file

    size_t done = 0;
    while (done < data.size()) {
        const size_t eol = data.find('\n', done);
        size_t length = (eol == std::string::npos ? data.size() : eol) - done;
        size_t step = length + 1;
        if (length > kMaxLine) {
            length = step = kMaxLine;
        } else if (eol == std::string::npos) {
            if (!last && length < kMaxLine) break;  // still being written
            step = length;
        }
        pos_.offset += static_cast<int64_t>(step);
        line(data.substr(done, length));
        done += step;
    }

    if (last) {
        close();
        pos_ = {now.st_ino, 0};
    }
}

} // namespace zion::client
