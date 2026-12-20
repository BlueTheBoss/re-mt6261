# Changelog

All notable changes to this project are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

History before this file started is recorded in `git log` and `docs/reports/`.

## [Unreleased]

### Added

- Static message bus and cooperative service registry (`services/bus.h/.c`):
  fixed-size messages from a PSRAM pool, channel multicast + unicast,
  topological service init with logged failures, reverse-order deinit, and a
  host test (`test-bus`). No locks: the kernel is cooperative.
- Keyed settings service (`services/settings.h/.c`): get/set over `sys_cfg_t`
  with UI-matched clamps, no-op on unchanged values, A/B NOR persistence, and
  a `BUS_CH_CFG` change broadcast; host test (`test-settings`).
- USB console `set <key> <value>` / `get <key>` commands; the shell subscribes
  to `BUS_CH_CFG` and reapplies the config, so console changes take effect
  live (verified in the simulator: theme 0 → 9 applied through the bus).
- `make -C firmware check` gate: layer-boundary check plus all host tests,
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
- OS log severity levels (`os_log_lvl`, global + per-tag module
  overrides, USB `loglevel` command) with a host test (`test-log`).
- The OS-log ring now lives in `.noinit`, so lines survive a crash or
  reset: clean shutdown flushes `LOG.TXT` to SD, the boot after a crash
  flushes `CRASH.TXT`, both with a `KOZO OS <hash> <date> reason= task=`
  header.
- Scene/app registry (`services/scene.h/.c`) with an app manifest
  (`apps/apps.c`) and a shell-internals seam (`services/ui_internal.h`);
  the Calculator is the first app moved out of `ui_shell.c`
  (`apps/app_calc.c`, verified by pixel-identical simulator output).

### Changed

- Watchdog feeding is now gated on kernel watchdog health: the heartbeat
  task stops kicking the WDT while any task is wedged, so a hung task
  resets the device instead of being hidden. The heartbeat also samples
  per-task stack high-water marks and activity counters into the OS log
  every 30 s.
- Shutdown and reboot have single owners (`sys_power_off`/`sys_do_reset`
  in the shell): every exit path logs its reason and deinits the service
  registry in reverse init order first.
