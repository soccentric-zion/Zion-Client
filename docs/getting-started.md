# Getting started with Zion-Client

## Prerequisites

- Docker usable without sudo, and Make (`make setup` checks this and adds the buildx and compose plugins).
- Zion-HAL checked out next to this repository.

## Build

```bash
make build   # Docker cross-build (ARM64)
```

## Run

On the board:

```bash
zion-client --config <path-to-client.conf>
```

Sample configuration is in `conf/`; `make deploy` copies the build to the boards set by `IP_A` and `IP_B`.

## Test

```bash
make test   # CTest in Docker (ARM64 via QEMU)
```

## Troubleshooting

- Unsupported modules can use a stub path, so a requested test is not evidence of a working hardware implementation.
