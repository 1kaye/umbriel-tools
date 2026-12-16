# umbriel-tools

Small, statically linked C (`musl-gcc`) utilities built for the **Umbriel** Wayland compositor and local Linux workstation workflows.

## Tools

| Tool | Source | Install Path | Purpose |
| --- | --- | --- | --- |
| `umbriel-monitor-watch` | `src/umbriel-monitor-watch.c` | `~/.local/bin/` | Zero-root NVIDIA/DRM ghost-monitor disconnect & auto-replug watcher using kernel DRM uevents + 4-byte I2C EDID heartbeat (`0x50`) and `umbriel config set/unset output.<name>.enabled`. |
| `umbriel-clip` | `src/umbriel-clip.c` | `~/.local/bin/` | Universal `Mod+C` / `Mod+V` / `Mod+X` clipboard helper for Umbriel that dispatches terminal vs GUI copy/paste shortcuts based on the focused window's `app_id`. |
| `asus-battery-threshold` | `src/system/asus-battery-threshold.c` | `/usr/local/bin/` | Re-applies cached `charge_control_end_threshold` values to sysfs after suspend/hibernate resume so `asus_wmi` resends the battery charge limit to the ASUS EC. |
| `pdftotspl` | `src/cups/pdftotspl.c` | `/usr/lib/cups/filter/` | CUPS filter normalizing IPP/browser page sizes for TSPL label printers. |

## Structure

```text
.
├── Makefile          # Auto-discovers src/*.c, src/system/*.c, and src/cups/*.c
├── src/              # User CLI/daemon tools -> ~/.local/bin/
│   ├── system/       # Root system tools -> /usr/local/bin/
│   └── cups/         # CUPS filters -> /usr/lib/cups/filter/
└── systemd/          # User systemd services -> ~/.config/systemd/user/
    └── system/       # System systemd services -> /etc/systemd/system/
```

To add a new tool in the future, drop a single `<name>.c` file into `src/`, `src/system/`, or `src/cups/` and run `make install-user` (or `make install-system` / `make install-cups`) — no `Makefile` changes needed.

## Build & Install

Requirements: `musl` (`musl-gcc`), `make`, `strip`.

```sh
# Build all static binaries into build/
make

# Install user tools to ~/.local/bin/
make install-user

# Install user systemd services and enable monitor watcher
make install-systemd
systemctl --user enable --now umbriel-monitor-watch.service

# Install system tools + system systemd services and enable ASUS resume hook
make install-system
sudo systemctl enable asus-battery-threshold-resume.service

# Install CUPS filter
make install-cups

# Clean build artifacts
make clean
```

## Notes for `umbriel-monitor-watch`

- Requires `i2c-dev` loaded and user access to `/dev/i2c-*` (e.g. `i2c` group / `ddcutil` udev rules) and `/dev/dri/card*` (`video` group).
- Test hardware binding without starting the daemon:
  ```sh
  umbriel-monitor-watch --probe
  ```
- Inspect logs:
  ```sh
  journalctl --user -u umbriel-monitor-watch.service -f
  ```
