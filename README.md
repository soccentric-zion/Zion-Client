# Zion-Client

On-device gRPC client that runs Zion hardware tests and reports the results.

Zion-Client is a C++17 daemon for AMD Zynq UltraScale+ (Kria KV260 and KR260). It takes run commands from Zion-Server, runs the tests through Zion-HAL and streams the results back. Test scripts can also call it directly through Zion-PySDK.

## Features

- Outbound gRPC stream to Zion-Server (port 50051 by default) that carries run commands, results, logs and status, and reconnects with exponential backoff
- Inbound `HalService` gRPC endpoint (port 50052 by default) that Zion-PySDK calls directly
- Run modes: single-shot, long-term, monitoring and event-based, with pause, resume and stop
- Test adapters for 38 hardware modules, calling the Zion-HAL C++ library
- SQLite spool that keeps results until the server acknowledges them and replays them after a reconnect
- Log forwarding from the systemd journal and extra files you list
- Unix diagnostic socket that returns the connection state, spool size and active runs as JSON
- Per-board settings on the persistent partition `/pst`, which override the packaged configuration

## Status

- Tested by the repository: unit tests for result serialisation, the run orchestrator, `HalService`, the application, shutdown and the installed files. They run in an ARM64 container under QEMU.
- Not recorded: any test result on AMD Zynq UltraScale+ (Kria KV260 and KR260) hardware.
- The registry lists 53 modules. A request for a module without test code is refused or skipped; that is not evidence that hardware works.
- `conf/client.conf` is rejected because its `server_address` line is part of a comment. Start from `conf/client.conf.sample`.
- `run.sh` has a shell syntax error and does not run. Start the binary directly.

## Quick start

You need:

- A Linux host with Docker, usable without sudo, and Make
- Zion-HAL checked out next to this repository; `make setup` clones it if it is missing

```bash
git clone https://github.com/soccentric-zion/Zion-Client.git
cd Zion-Client
make setup
make build
```

The binary is `build/cross/bin/zion-client`. Copy it to the board with the libraries from `build/cross/lib`. The user that runs the client needs write access to `/var/lib/zion`. Then, in the directory with the binary:

```bash
LD_LIBRARY_PATH=<library-directory> ./zion-client --config /etc/zion/client.conf
```

## Configuration

The client reads `/etc/zion/client.conf` (TOML) unless you pass `--config`. Options: `--config PATH` and `--debug`. Put `--debug` first.

Minimal configuration for the board, in `/etc/zion/client.conf`:

```toml
server_address = "192.168.1.100"   # your Zion-Server
server_port    = 50051
```

Values in `/pst/zion/client.conf` override `/etc/zion/client.conf` key by key, and survive updates. A board usually sets only `server_address` there.

| Key | Default |
|---|---|
| `server_address` | required |
| `server_port` | `50051` |
| `hal_service_bind` | `0.0.0.0` |
| `hal_service_port` | `50052` |
| `spool_path` | `/var/lib/zion/spool/spool.db` |
| `result_spool_cap_bytes` | 2 GiB |
| `log_spool_cap_bytes` | 500 MiB |
| `client_id_path` | `/pst/zion/client_id` if writable, else `/var/lib/zion/client_id` |
| `modules_yaml_path` | `zion/modules.yaml` in the install data directory |
| `tls_ca`, `tls_cert`, `tls_key` | empty (plaintext); paths to PEM files |
| `log_paths` | empty; extra log files to forward |

For a local trial, `conf/client.conf.dev` binds to loopback and expects a server on `127.0.0.1:50051`.

`HalService` is meant for a trusted lab network. On any other network, set `hal_service_bind = "127.0.0.1"` or restrict the port with a firewall.

### Service

`systemd/zion-client.service` runs `/usr/bin/zion-client` as the user `zion` and restarts it on failure. The Yocto image installs it. On another system, `sudo systemd/install.sh <path-to-binary>` creates the user, installs the binary, the sample configuration and the unit, and starts the service; `--no-start` skips the start.

```bash
systemctl status zion-client
journalctl -u zion-client
```

The meta-zion recipe installs the client in `zion-image-ivv`, not in the production image.

## Commands

| Command | Purpose |
|---|---|
| `make setup` | Check Docker, buildx and ARM64 emulation, and clone the HAL if it is missing |
| `make build` | Build in Docker for ARM64 |
| `make test` | Run the unit tests in Docker (ARM64 under QEMU) |
| `make list` | List the built programs |
| `make deploy`, `make deploy-a`, `make deploy-b` | Copy the build to both boards, or to one |
| `make run-a [name]`, `make run-b [name]` | Run one program on a board, or all of them without a name |
| `make docker-shell` | Open a shell in the build container |
| `make clean` | Remove the build directory |
| `make ci` | Run the setup, build, test and lint stages through `bootstrap.sh` |
| `make help` | List all targets |

`make format`, `make lint` and `make doc` exist, but the Docker image does not contain clang-format, cppcheck or Doxygen, so they fail.

Deployment copies to `/tmp/acu-test` on the boards given by `IP_A` and `IP_B`, for example `make deploy-a IP_A=192.168.1.50`. The SSH user comes from `HAL_SSH_USER` (default `root`) and an optional password from `HAL_SSH_PASS`, which needs `sshpass`. Use it only on a trusted lab network.

## Testing

```bash
make test
```

This runs the unit tests for result serialisation, the run orchestrator, `HalService`, the application, shutdown and the installed files in Docker. No board or server is needed. Add or change tests in `tests/`.

## Repository layout

| Path | Contents |
|---|---|
| `src/` | Daemon: configuration, stream, spool, run orchestrator, adapters, `HalService`, logs |
| `conf/` | Example configuration files |
| `systemd/` | Service unit and install script |
| `tests/` | GoogleTest unit tests |
| `cmake/` | CMake helper modules |
| `docker/` | Build image |
| `docs/` | Guides and the system diagram |
| `bootstrap.sh` | Runs the CI stages |

## How it fits

![How Zion-Client fits in](docs/diagrams/system.drawio.svg)

It builds against Zion-HAL, streams results to Zion-Server over gRPC, and serves a gRPC HalService that Zion-PySDK connects to. meta-zion builds it for the IVV image.

## Documentation

- [Getting started](docs/getting-started.md)
- [Overview](docs/overview.md)
- [Changelog](CHANGELOG.md)

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security problems as described in [SECURITY.md](SECURITY.md), not in a public issue.

## License

Dual licensed: AGPL-3.0-only ([LICENSE](LICENSE)) or a [proprietary license](LICENSE-PROPRIETARY.md). Third-party code keeps its own license.
