#include "config/os_release.h"

#include <unistd.h>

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

std::string read_model(const std::string& path) {
    std::ifstream in(path);
    std::string model;
    std::getline(in, model, '\0');  // the device tree ends it with a NUL
    while (!model.empty() && (model.back() == '\n' || model.back() == ' ')) model.pop_back();
    return model;
}

std::string read_hostname() {
    char name[256] = {};  // the last byte stays NUL
    return ::gethostname(name, sizeof(name) - 1) == 0 ? name : "";
}

} // namespace zion::client::config
