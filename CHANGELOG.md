# Changelog

All notable changes to this project are documented in this file.

The format is inspired by Keep a Changelog and follows Semantic Versioning for tags.

## [1.0.7] - 2026-12-27

### Changed

- Preload: skip the change-notification `read()` on input events while the
  config directory is not being watched, for example before it exists. The
  250 ms `stat()` fallback still finds the directory and re-arms the watch.
  (#50, by @ritesh-777)

## [1.0.6] - 2026-12-26

### Fixed

- GUI: say that WSF is off when factors are saved while GNOME Preload is
  disabled, offer to turn it on from the message, and explain the consequence
  next to the switch.
- Preload: `WSF_TRACE=1` no longer makes libinput log a client bug for every
  traced event, and reports the axis source of wheel, finger and continuous
  scroll events instead of 0.

## [1.0.5] - 2026-12-23

### Fixed

- Clear the user preload before source removal, including multiarch installs,
  and preserve other libraries, directives and saved factors. Remove stale
  entries under the same lock used to check and remove installation files.
- Keep WSF in the GNOME Session launcher environment so Shell can load it
  alongside other preload libraries.
- Keep amplified pinch zoom-out scales positive and serialize factor writes.
- Save pending GUI changes on close, refresh after errors, and support
  libadwaita 1.2.
- Apply the same effective vertical scroll factor from both Hyprland commands
  and report live application failures.
- Update the Debian download example and verify package checksums without
  including the checksum manifest itself.

## [1.0.4] - 2026-11-07

### Fixed
- Icon: the SVG app icon opened with a comment before the `<svg>` tag, and
  gdk-pixbuf did not recognise it as an image, so GNOME menus showed a blank
  icon (Ubuntu 26.04, Yaru). The comment now sits inside the `<svg>` element;
  the artwork is unchanged. (#45, reported by @dradoaica)

### Added
- `scripts/check-icons.sh` loads the app icon the way GNOME does, through
  gdk-pixbuf: the SVG at menu sizes, every PNG at the size its folder says,
  all under the name the desktop file asks for. CI runs it on every push,
  and the distro smoke tests run it on the installed icons with each
  distribution's own gdk-pixbuf, so an icon that a menu cannot show never
  reaches a release again.
- The Arch smoke lane upgrades the container in full (`pacman -Syu`): a
  plain `-Sy` left Python 3.14.9 next to the image's older glibc, and meson
  could not start.

## [1.0.3] - 2026-11-03

### Added
- `scripts/bump-version.sh` writes a new version into the six files that
  carry one, with the Debian, rpm and AppStream entries generated from the
  CHANGELOG; `scripts/check-version.sh` reads them back, in CI on every
  push and before every publish on a tag.

### Fixed
- Preload: a factor change is applied from the next scroll or pinch event
  instead of up to 250 ms later. The config directory is watched with a
  non-blocking inotify fd; the 250 ms `stat()` stays as the fallback for
  network homes and for a config directory created after login.
  (#42, by @ritesh-777)

## [1.0.2] - 2026-10-30

### Fixed
- Packaging: the Debian packages of 1.0.1 were still versioned 1.0.0,
  because `debian/changelog` had not been bumped. No code changes.

## [1.0.1] - 2026-10-30

### Changed
- New app icon, drawn as a vector in the GNOME app icon style: two
  fingertips sliding along an arc on a touchpad, no hand, no gauge. The
  scalable SVG is now installed next to the 128, 256 and 512 PNG sizes,
  which are rendered from it.

## [1.0.0] - 2026-07-31

First stable release. The GNOME backend has been in daily use for months and
the project now has a defined, supported surface: GNOME Wayland.

### Added
- Meson feature option `hyprland` (default disabled) that gates the whole
  Hyprland integration: code, launchers, session file and Lua helper.

### Changed
- The GUI was rebuilt on current GNOME HIG: `Adw.PreferencesPage` boxed-list
  layout, stock symbolic icons aligned as row prefixes, equal-length sliders
  with a single default mark, a contextual per-row undo button that only
  appears off-default, and an `Adw.SwitchRow` for the GNOME preload.
- Diagnostics moved out of the main window: the same `wsf doctor` output now
  fills About > Troubleshooting > Debugging Information, with copy and save
  built in.

### Removed
- Hyprland as a supported first-class backend. Default builds carry no
  Hyprland behavior and install no Hyprland files; `-Dhyprland=enabled`
  restores it as an unsupported opt-in module.
- The in-window Diagnostics panel and its Run doctor / Copy diagnostics
  buttons (superseded by the About dialog debug info).

## [0.3.3] - 2026-06-11

### Added
- GitHub Release automation: pushing a `v*` tag now builds RPM, SRPM, Debian
  package artifacts, checksum files, and uploads them to the matching GitHub
  Release.
- Manual GitHub Actions workflow for publishing generated source RPMs to Fedora
  COPR once the `COPR_CONFIG` repository secret is configured.
- RPM and Debian packaging templates, plus containerized package build tests.

### Changed
- Distribution packaging documentation now distinguishes temporary GitHub
  Actions artifacts, permanent GitHub Release assets, AUR packages, COPR, OBS,
  PPA, and official distro repositories.

## [0.3.2] - 2026-05-19

### Added
- Hyprland 0.55+ Lua config support for live scroll application. WSF now
  detects when the Lua config manager is active and applies
  `input:touchpad:scroll_factor` through `hyprctl eval 'hl.config(...)'`.
- Optional generic Hyprland Lua helper at
  `data/hyprland/wsf.lua`, installed as
  `/usr/share/wayland-scroll-factor/hyprland/wsf.lua` for system packages.
  It can be loaded from `hyprland.lua` to reapply WSF scroll settings after
  Lua config reloads.

### Changed
- `wsf apply` now verifies the live Hyprland scroll value after applying a
  factor, so it no longer reports success when Hyprland ignores the runtime
  update.
- `wsf status` and `wsf doctor` now report the Hyprland scroll apply method:
  `keyword` for legacy/hyprlang configs or `lua-eval` for Lua configs.

## [0.3.1] - 2026-05-14

### Added
- Hyprland: install an optional `Hyprland (WSF gestures)` Wayland session and a
  `wsf-start-hyprland` launcher so users can enable gesture preload from the
  greeter without editing login-manager configuration.
- `wsf repair` command to repair stale or missing per-user GNOME preload setup
  without hand-editing `~/.config/environment.d`.

### Fixed
- GUI: copying diagnostics now uses GTK4 clipboard content providers instead of
  the removed `Gdk.Clipboard.set_text()` API.
- GUI: avoid requesting a zero-height window minimum, which could trigger
  pixman invalid-rectangle warnings on some GTK/libadwaita stacks.
- User-manager diagnostics now read `systemctl --user show-environment`
  portably and filter it inside WSF, avoiding systems where
  `show-environment LD_PRELOAD` is not accepted.
- `wsf repair` validates the exact installed `libwsf_preload.so` path, uses the
  effective final `LD_PRELOAD=` assignment, removes stale WSF preload entries,
  and preserves unrelated preload entries.

## [0.3.0] - 2026-05-09

### Added
- Hyprland native scroll backend using `hyprctl keyword input:touchpad:scroll_factor`.
- `wsf-hyprland` launcher shim for Hyprland pinch zoom/rotate
  gesture tuning through `start-hyprland --path`.
- `wsf-session-wrapper` for greeters such as tuigreet, including
  setups where remembered sessions bypass a static `--cmd`.
- New `docs/how-it-works.md` guide describing GNOME preload, Hyprland native
  scroll, Hyprland gesture preload, safety boundaries, and verification.
- New `wsf apply` command to reapply saved settings to supported live compositor backends.
- `wsf status` and `wsf doctor` now report Hyprland backend availability, the
  live touchpad scroll factor, and gesture preload state.
- Hyprland backend documentation and troubleshooting notes.

### Changed
- The GUI reads the live Hyprland touchpad scroll factor when running under Hyprland and keeps vertical/horizontal scroll sliders synchronized there, matching Hyprland's single native scroll factor.
- GNOME preload reload behavior is more resilient on recent Mutter/GNOME builds.
- Factor parsing is locale-independent, so decimal config values such as `0.05`
  work correctly under comma-decimal locales.
- Hyprland diagnostics now report whether the gesture preload is actually mapped
  inside the running compositor process.

### Fixed
- GNOME scroll scaling no longer falls back to `1.0` under locales where
  `strtod()` expects comma decimals.
- Hyprland pinch zoom/rotate activation now has a documented session-wrapper
  path for greeters that select or remember sessions.

## [0.2.2] - 2026-04-10

### Fixed
- `libwsf_preload.so` now removes its own `LD_PRELOAD` entry from child processes after load, reducing inherited-preload failures with sandboxed apps such as snaps.
- `wsf enable` / `wsf disable` now try `systemctl --user daemon-reexec` automatically so `~/.config/environment.d` changes are more likely to be picked up without requiring a full reboot.
- `wsf doctor` and `wsf status` now report whether `systemd --user` and the running `gnome-shell` process have actually picked up WSF.

### Changed
- Runtime factor changes now reload live inside an already-active `gnome-shell`, so `wsf set ...` no longer requires logout/login once WSF is enabled and loaded.
- Project version bumped to `0.2.2`.

## [0.2.1] - 2026-03-06

### Fixed
- `bootstrap.sh`: Fedora/DNF dependency handling now tries `libinput-utils` first, with fallback to `libinput-tools`.
- `install.sh`: Meson setup now passes the source directory explicitly, fixing one-shot installs launched outside the repo root.
- GUI startup crash fixed on environments where `Gtk.Widget.set_accessible_name()` is not available in Python bindings.

### Changed
- Project version bumped to `0.2.1`.

## [0.2.0] - 2026-01-18

### Added
- Initial public testing release.
- User-level preload library and CLI (`wsf`) for scroll/pinch tuning on GNOME Wayland.
- Optional GNOME/libadwaita GUI (`wsf-gui`) with diagnostics view.
- One-shot bootstrap installer and user install/uninstall scripts.
