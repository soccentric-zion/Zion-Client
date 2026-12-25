#include "config/os_release.h"

#include <fstream>

namespace zion::client::config {

std::string read_os_version(const std::string& path) {
    std::ifstream in(path);
    std::string line, version_id;
    while (std::getline(in, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const auto key = line.substr(0, eq);
        auto value = line.substr(eq + 1);
        if (value.size() >= 2 && (value.front() == '"' || value.front() == '\'') &&
            value.back() == value.front())
            value = value.substr(1, value.size() - 2);
        if (key == "PRETTY_NAME") return value;
        if (key == "VERSION_ID") version_id = value;
    }
    return version_id;
}

} // namespace zion::client::config
