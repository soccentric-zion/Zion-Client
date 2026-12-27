# Changelog

Notable changes to this repository, newest first.

## Unreleased

- Add the proprietary license notice, contributing guide, security policy and this changelog.

## 2026-12-27

- Standardise README and add getting started guide and system diagram

## 2026-12-25

- Report the board's name and model
- Keep the board id private
- Remove the unused update code
- Read the configured log files
- Fix encrypted connections between board and server
- Let each board keep its own server address
- Update the module count
- Stop SDK streams without waiting for the next tick
- Notice when the network drops
- Keep unsent logs after a restart
- Collect board logs and show them
- Mark runs as failed when the board restarted
- Remove logs the server already has
- Allow the SDK to reach the board
- Add the FPGA tests to the client
- Add the RPU tests to the client
- Turn on the CAN bus tests
- Return all test results to the SDK
- Use the SDK's test settings on the board
- Report why a board refused a run
- Ship the module list with the client
- Make pause and resume work on the board
- Stop the test on the board when a run is cancelled
- Stop two tests using the same hardware at once
- Trigger event tests on the chosen condition
- Respect the interval and duration of long runs
- Only say connected when the server answers
- Run only the tests that were selected
- Resend all unsent results and logs after reconnecting
- Reconnect as soon as the server goes away
- Remove finished runs from the board's list
- Report the board's OS and HAL versions

## 2026-12-24

- Stop at once: the janitor's wait, the retry wait and a call to a silent server end when the daemon is stopped
- zion-client.service: create the spool directory, without it the daemon died at every boot

## 2026-12-23

- Write the company name as SOCCENTRIC
- Switch license from MIT to AGPL-3.0, with a production license option

## 2026-12-04

- build: no-sudo setup; .basecamp.yml runs make only
- ci: install docker-buildx for BuildKit builds [skip ci]
- ci: set up Basecamp pipeline for a clean runner [skip ci]

## 2026-12-03

- Remove .github folder [skip ci]
- Add Basecamp pipeline [skip ci]

## 2026-12-02

- build: make the Docker build the default make target
- test: run only the client test suite in Docker
- build: use repo Docker image and auto-build it if missing

## 2026-12-01

- Initial public release of Zion-Client
