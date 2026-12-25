#pragma once

#include <string>

namespace zion::client::config {

// PRETTY_NAME of an os-release file, or VERSION_ID without it; empty if neither.
std::string read_os_version(const std::string& path = "/etc/os-release");

// The model a device tree names; empty without one.
std::string read_model(const std::string& path);

// This machine's host name.
std::string read_hostname();

} // namespace zion::client::config
