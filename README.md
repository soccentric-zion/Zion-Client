# Zion-Client

## Overview

Zion-Client is a C++17 embedded-Linux daemon that runs hardware verification workloads on the device, spools results in SQLite and reports them. It is cross-built for ARM64 in Docker and runs as a systemd service.

## How it fits

![How Zion-Client fits in](docs/diagrams/system.drawio.svg)

It builds against Zion-HAL, streams results to Zion-Server over gRPC, and serves a gRPC HalService that Zion-PySDK connects to. meta-zion builds it for the IVV image.

## Getting started

See [Getting started](docs/getting-started.md).

Background and reference: [docs/overview.md](docs/overview.md).

## License

Dual licensed: AGPL-3.0-only (see [LICENSE](LICENSE)), or a production license for closed-source products (contact info@soccentric.com). Third-party code keeps its own license.
