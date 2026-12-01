# Phase 2a test helpers

These are **test-only** and are deployed to `/tmp/taiji-phase2/bin` by
`scripts/deploy.sh`. They do not modify the installed Taiji scripts.

- `swaymsg` — translates the small swaymsg subset used by
  `/usr/libexec/taiji/taiji-overview`, `taiji-overview-close`,
  `taiji-capture`, `taiji-run-app`, `taiji-scale` and `taiji-task-open` to
  `taiji-compositor-ctl`. It is only placed on `PATH` inside the isolated
  test session; the system `/usr/bin/swaymsg` and the real sway socket are
  never used.
- `fake-sway-socket.sh` — creates a dummy
  `$XDG_RUNTIME_DIR/sway-ipc.*` socket. Several helpers only test that a socket
  exists before calling swaymsg. The shim never connects to it, and the real
  sway session is unreachable because the nested session uses an isolated
  `XDG_RUNTIME_DIR`.

A production integration should replace this shim with a `taiji-wm` helper:

```sh
if [ -S "${TAIJI_COMPOSITOR_SOCKET:-}" ]; then
    taiji-compositor-ctl ...
elif [ -n "${SWAYSOCK:-}" ]; then
    swaymsg ...
else
    : # Plasma / no-op
fi
```

The compositor itself never depends on swaymsg, SWAYSOCK, layer-shell or sway
IPC.
