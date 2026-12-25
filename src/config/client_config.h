#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/result.h"

namespace zion::client::config {

struct ClientConfig {
    // gRPC server (outbound — connects to Zion-Server)
    std::string server_address;
    uint16_t    server_port{50051};

    // HalService listener (inbound — PySDK connects here; no DB writes)
    // Default port 50052; set hal_service_bind = "127.0.0.1" to restrict access.
    std::string hal_service_bind{"0.0.0.0"};
    uint16_t    hal_service_port{50052};

    // Identity — loaded or generated at startup; persisted separately.
    // client_id_path is the file where the UUID is stored.  Unset, it is
    // <board_dir>/client_id, or <state_dir>/client_id without a board_dir.
    std::string client_id;
    std::string client_id_path;

    // Spool
    std::string spool_path{"/var/lib/zion/spool/spool.db"};
    uint64_t    result_spool_cap_bytes{2ULL * 1024 * 1024 * 1024};
    uint64_t    log_spool_cap_bytes{500ULL * 1024 * 1024};

    // Extra log paths to tail
    std::vector<std::string> log_paths;

    // Run with --follow to read the journal.
    std::string journalctl_path{"journalctl"};

    // Names the board; reported to the server.  Not read from client.conf.
    std::string model_path{"/proc/device-tree/model"};

    // Path to modules.yaml (read-only reference to HAL registry)
    std::string modules_yaml_path{ZION_MODULES_YAML};

    // TLS: paths of PEM files; all empty = plaintext
    std::string tls_ca;
    std::string tls_cert;
    std::string tls_key;

    // Parse /etc/zion/client.conf (TOML), then board_dir/client.conf if there
    // is one: what it sets wins.  board_dir is on the persistent partition, so
    // its settings and the client id survive an update.
    // Also loads or creates the client id.
    static Result<ClientConfig> load(const std::string& path,
                                     const std::string& board_dir = "/pst/zion",
                                     const std::string& state_dir = "/var/lib/zion");
};

} // namespace zion::client::config
