#pragma once
// log/FileTail.h — the lines added to one log file, followed across rotation
// (the file renamed and started anew), truncation and restarts.

#include <sys/types.h>

#include <cstdint>
#include <functional>
#include <string>

namespace zion::client {

// How far a file has been read; inode 0 means it has not been seen.
struct FilePosition {
    ino_t   inode  = 0;
    int64_t offset = 0;
};

class FileTail {
public:
    // `saved` is where an earlier run stopped.  Without it a file that exists
    // now is read from its end, and one that appears later from its start.
    FileTail(std::string path, FilePosition saved);
    ~FileTail();

    FileTail(const FileTail&)            = delete;
    FileTail& operator=(const FileTail&) = delete;

    // Hands over some of the new lines; call again for the rest.  position()
    // already covers a line when `line` gets it.
    void read(const std::function<void(const std::string&)>& line);

    const std::string& path() const { return path_; }
    FilePosition position() const { return pos_; }

private:
    // Opens `file` to go on at `offset`.
    bool open(const std::string& file, int64_t offset);
    void close();

    std::string  path_;
    FilePosition pos_;
    int          fd_ = -1;
    bool         warned_ = false;
};

} // namespace zion::client
