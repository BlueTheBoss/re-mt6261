# Changelog

All notable changes to this project are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

History before this file started is recorded in `git log` and `docs/reports/`.

## [Unreleased]

### Added

- `make -C firmware check` gate: layer-boundary check plus all six host tests,
  with the tests listed explicitly so a skipped test fails loudly.
- GitHub Actions CI (`.github/workflows/ci.yml`): firmware build, host checks
  and simulator compile.
- Build identity (`GIT_HASH`, `BUILD_DATE`) embedded in the `ver` console
  command, the About screen and the boot splash (`firmware/version.h`,
  `VER_DEFS` in the Makefile).
- `uidump` USB console command: scene stack, focused row and visible list
  labels as one line, for scripted simulator/device testing
  (`ui_app_debug_dump()`).
- `.clang-format` matching the house style, and this changelog.
