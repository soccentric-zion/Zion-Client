#pragma once

#include "common/result.h"
#include <string>

namespace zion::client::config {

// Takes the file away from everyone but its owner.  No file is fine.
void keep_private(const std::string& path);

// Reads the client UUID from `path`, which is left readable by its owner only.
// If the file does not exist, generates a UUID via /proc/sys/kernel/random/uuid,
// creates all parent directories, and writes it atomically.
// Returns the UUID string (no trailing newline).
Result<std::string> load_or_create_client_id(const std::string& path);

} // namespace zion::client::config
