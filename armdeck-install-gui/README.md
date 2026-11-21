# armdeck-install-gui

Standalone fullscreen wizard for installing ArmDeck to the internal
eMMC/UFS/NVMe storage.  It is only a GUI around the existing
`/usr/local/bin/armdeck-install`; it never partitions or copies anything by
itself and never modifies ARMDECKSYS.

## Flow

1. `disks --json` — pick an internal disk that is not removable, not the
   running system, not mounted, has `userdata`, and is not installed.
2. `probe --target DEV --json` — target, SD source, system image and
   `constraints` (partition size floors).
3. Personalisation — system locale, timezone, default Wayland session,
   optional hostname and autologin.  All options default to "keep the image
   default"; if nothing was changed the GUI passes **no** personalisation
   flags, so the installer takes its fast path and writes no overlay files.
4. Sizes — ESP / ARMDECK / DATA; every change re-runs `plan`, and the GUI
   displays the real `partitions[].number` from `plan`.
5. Confirmation — the target serial (or `ERASE`) must be typed.
6. `install --json-events` — streamed progress, cancel via SIGTERM to the
   installer's process group (and every descendant, in case sudo's `use_pty`
   put the installer in another group), no automatic reboot.

Messages and the cancel confirmation are drawn as in-window overlays rather
than native `QMessageBox` windows, so they render identically under the
Wayland session, a bare X server and the offscreen test backend.

## CLI adapter

All CLI calls live in `src/installer_cli.cpp`.  `disks` runs unprivileged;
`probe`, `plan`, `install` and `verify` are run through `sudo -n` as the
`armdeck`/wheel user (the package installs a sudoers rule limited to
`armdeck-install` and `systemctl reboot`).  If the GUI itself is root it
calls the script directly, so cancellation still reaches the installer.

## Progress mapping

| event | overall |
|---|---:|
| `step.write-test` start | 5% |
| `step.partition` done | 20% |
| `step.format` done | 30% |
| `progress.copy-system` | `30 + percent * 0.50` (30–80%) |
| `step.customize` start | 84% |
| `step.verify` done | 90% |
| `done` | 100% |

`copy-system` may sit at 100% while the installer verifies ARMDECKSYS
sha256; the GUI never times out.  This mapping follows the task brief; the
CLI document §5.8 mentions 0.55/85%, but the task acceptance uses 0.50.

## Build / test

```sh
# build the package (ArmDeck repo)
./packages/armdeck-install-gui/build.sh force

# run with a mock installer, windowed, no real disks
ARMDECK_INSTALL_BIN=$PWD/test/mock-armdeck-install \
ARMDECK_INSTALL_NO_SUDO=1 \
ARMDECK_INSTALL_GUI_WINDOWED=1 ./build/armdeck-install-gui
```

`test/mock-armdeck-install` covers disks/probe/plan/install events and the
`MOCK_INSTALL_FAIL=1` / `MOCK_PROBE_FAIL=1` error paths.
