#include "config/client_config.h"
#include "config/client_id.h"

#include <toml++/toml.hpp>
#include <spdlog/spdlog.h>

#include <unistd.h>

#include <filesystem>

namespace zion::client::config {

Result<ClientConfig> ClientConfig::load(const std::string& path,
                                        const std::string& board_dir,
                                        const std::string& state_dir) {
    namespace fs = std::filesystem;
    toml::table base, own;
    const std::string own_path = board_dir + "/client.conf";
    try {
        base = toml::parse_file(path);
        if (fs::exists(own_path)) own = toml::parse_file(own_path);
    } catch (const toml::parse_error& e) {
        const std::string file = e.source().path ? *e.source().path : path;
        return Result<ClientConfig>::err("TOML parse error in " + file + ": " + e.what());
    }
    // A setting from the board's own file, else from the image's.
    const auto tbl = [&](const char* key) { return own.contains(key) ? own[key] : base[key]; };

    ClientConfig cfg;

    // Required
    auto addr = tbl("server_address").value<std::string>();
    if (!addr) {
        return Result<ClientConfig>::err("missing required field: server_address");
    }
    cfg.server_address = *addr;

    // Optional with defaults
    if (auto v = tbl("server_port").value<int64_t>()) {
        if (*v < 1 || *v > 65535) {
            return Result<ClientConfig>::err("server_port out of range");
        }
        cfg.server_port = static_cast<uint16_t>(*v);
    }

    if (auto v = tbl("hal_service_port").value<int64_t>()) {
        if (*v < 1 || *v > 65535) {
            return Result<ClientConfig>::err("hal_service_port out of range");
        }
        cfg.hal_service_port = static_cast<uint16_t>(*v);
    }
    if (auto v = tbl("hal_service_bind").value<std::string>()) { cfg.hal_service_bind = *v; }

    if (auto v = tbl("spool_path").value<std::string>())         { cfg.spool_path      = *v; }
    if (auto v = tbl("client_id_path").value<std::string>())     { cfg.client_id_path  = *v; }
    if (auto v = tbl("journalctl_path").value<std::string>())    { cfg.journalctl_path = *v; }
    if (auto v = tbl("modules_yaml_path").value<std::string>())  { cfg.modules_yaml_path = *v; }
    if (auto v = tbl("tls_ca").value<std::string>())             { cfg.tls_ca          = *v; }
    if (auto v = tbl("tls_cert").value<std::string>())           { cfg.tls_cert        = *v; }
    if (auto v = tbl("tls_key").value<std::string>())            { cfg.tls_key         = *v; }

    if (auto v = tbl("result_spool_cap_bytes").value<int64_t>()) {
        cfg.result_spool_cap_bytes = static_cast<uint64_t>(*v);
    }
    if (auto v = tbl("log_spool_cap_bytes").value<int64_t>()) {
        cfg.log_spool_cap_bytes = static_cast<uint64_t>(*v);
    }

    if (const toml::array* arr = tbl("log_paths").as_array()) {
        for (const auto& elem : *arr) {
            if (auto s = elem.value<std::string>()) {
                cfg.log_paths.push_back(std::move(*s));
            }
        }
    }

    // Load (or create) the persistent client identity.  client.conf can name
    // the file (several instances on one machine, tests).
    if (cfg.client_id_path.empty()) {
        const std::string old_path = state_dir + "/client_id";
        const std::string kept     = board_dir + "/client_id";
        if (fs::exists(kept)) {
            cfg.client_id_path = kept;
        } else if (::access(board_dir.c_str(), W_OK | X_OK) == 0) {
            cfg.client_id_path = kept;
            std::error_code ec;  // without an old id a new one is made
            keep_private(old_path);  // the copy takes over its mode
            fs::copy_file(old_path, kept, ec);
        } else {
            cfg.client_id_path = old_path;
        }
    }
    auto id = load_or_create_client_id(cfg.client_id_path);
    if (!id) {
        return Result<ClientConfig>::err("client_id: " + id.error());
    }
    cfg.client_id = *id;

    spdlog::debug("config loaded: server={}:{} spool={} client_id={}",
        cfg.server_address, cfg.server_port, cfg.spool_path, cfg.client_id);

    return Result<ClientConfig>::ok(std::move(cfg));
}

} // namespace zion::client::config
