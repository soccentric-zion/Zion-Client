#pragma once

#include <string>

namespace zion::client::config {

// PRETTY_NAME of an os-release file, or VERSION_ID without it; empty if neither.
std::string read_os_version(const std::string& path = "/etc/os-release");

} // namespace zion::client::config
