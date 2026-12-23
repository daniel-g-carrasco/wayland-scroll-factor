# Install

## Arch Linux / AUR

Stable release:

```
yay -S wayland-scroll-factor
```

Latest Git build:

```
yay -S wayland-scroll-factor-git
```

Without an AUR helper:

```
git clone https://aur.archlinux.org/wayland-scroll-factor.git
cd wayland-scroll-factor
makepkg -si
```

Use `wayland-scroll-factor` for normal installs. Use
`wayland-scroll-factor-git` only if you want the latest `main` branch changes
before the next release.

## Dependencies

Dependency names vary by distribution. See
[`dependencies.md`](dependencies.md) for upstream links and package names for
Arch, Debian/Ubuntu, Fedora, openSUSE, and Gentoo.

In this project, `wsf` means the command installed by Wayland Scroll Factor. It
is not a separate dependency package unless your distribution packages WSF
itself.

## Build

```
meson setup build --prefix="$HOME/.local"
ninja -C build
```

## Install (per-user)

```
meson install -C build
```

Or use the helper script:

```
./scripts/install.sh
```

One-shot bootstrap from `main` (installs dependencies, clones the repo, runs install):

```
curl -fsSL https://raw.githubusercontent.com/daniel-g-carrasco/wayland-scroll-factor/main/scripts/bootstrap.sh | bash
```

This installs:
- `libwsf_preload.so` in the prefix's Meson library directory, under
  `wayland-scroll-factor/` (for example `lib`, `lib64`, or `lib/<triplet>`)
- `~/.local/bin/wsf`
- `~/.local/bin/wsf-gui`
- `~/.local/share/applications/io.github.danielgrasso.WaylandScrollFactor.desktop`
- icons under `~/.local/share/icons/hicolor/`
- AppStream metadata under `~/.local/share/metainfo/`

The Hyprland opt-in build also installs the `wsf-hyprland`,
`wsf-session-wrapper` and `wsf-start-hyprland` launchers, the Hyprland session
entry, and the optional `wsf.lua` integration file.

## Build Arch Package From This Repo

From this repo:

```
cd packaging/aur-stable
makepkg -si
```

This installs system-wide under `/usr`.

## Configure and enable

Use the CLI from this checkout. If you are using the released 1.0.4 executable
and already have a WSF environment file, see
[manual recovery](#recover-without-the-cli-or-user-bus) first. Older `enable`
and `repair` commands can rewrite the whole file.

```
./build/tools/wsf set 0.35
./build/tools/wsf enable
```

(If installed, you can also run `~/.local/bin/wsf` instead of `./build/tools/wsf`.)

Then log out and log back in (or reboot).

Notes:
- `wsf enable` reloads the user manager with `daemon-reload` and checks whether
  it supplies WSF before asking you to start a new session.
- If diagnostics show a missing, commented, stale, or unloaded preload setup,
  run `wsf repair`, then log out and log back in. The repair command rewrites
  WSF's per-user `environment.d` assignment when needed. It preserves unrelated
  preload entries and accepts an alias that resolves to the installed library.
- Once WSF is active in `gnome-shell`, later `wsf set ...` changes are re-read
  by the preload on handled gesture events. They should not require another
  logout, but test with a new gesture after changing values.
- On Hyprland, scroll factor changes apply live through `hyprctl` when a
  running Hyprland session is detected. WSF uses `hyprctl keyword` on legacy
  configs and `hyprctl eval` on Hyprland 0.55+ Lua configs. Use `wsf apply` to
  reapply the saved config.
- To persist Hyprland live settings across compositor restarts, keep static `touchpad.scroll_factor` commented out and add the documented `wsf apply` autostart command to your Hyprland startup config.

## Config file

Path: `~/.config/wayland-scroll-factor/config`

Supported keys:

```
factor=0.35
scroll_vertical_factor=0.35
scroll_horizontal_factor=0.35
pinch_zoom_factor=1.00
pinch_rotate_factor=1.00
```

Notes:
- `factor` is the legacy setting; it applies to scroll axes when per-axis keys
  are not set.
- Per-axis keys override `factor`.
- For a positive, finite pinch scale, WSF normally applies
  `1 + (scale - 1) * pinch_zoom_factor`. When the scale is below 1 and the
  factor is above 1, WSF uses `scale / (scale + (1 - scale) * pinch_zoom_factor)`
  to keep the result positive. Nonpositive and nonfinite inputs pass through.

`wsf set <factor>` and `wsf set --factor <factor>` set both scroll axes,
including any per-axis values previously saved in the GUI. An explicit
per-axis option in the same command takes precedence. Pinch factors are
independent. The GUI displays the saved values; `wsf get` includes valid
overrides from the calling environment. `wsf status` also reports any
factor overrides it can observe in GNOME Shell.

Environment overrides:

```
WSF_FACTOR=0.35
WSF_SCROLL_VERTICAL_FACTOR=0.35
WSF_SCROLL_HORIZONTAL_FACTOR=0.35
WSF_PINCH_ZOOM_FACTOR=1.00
WSF_PINCH_ROTATE_FACTOR=1.00
WSF_LIB_PATH=/custom/path/libwsf_preload.so
WSF_DEBUG=1
```

## Hyprland (Opt-in Module)

Everything in this section requires a build configured with
`-Dhyprland=enabled`; default builds and default packages do not include it
(see [hyprland.md](hyprland.md)).

WSF uses Hyprland's native `input:touchpad:scroll_factor` setting for live
touchpad scroll tuning:

```
wsf set 0.35
wsf apply
wsf doctor
```

Hyprland currently exposes one touchpad scroll factor for both vertical and
horizontal axes.

For pinch zoom/rotate, launch Hyprland through WSF's shim while keeping
`start-hyprland` in the launch chain:

```
start-hyprland --path "$(command -v wsf-hyprland)" -- --config ~/.config/hypr/hyprland.conf
```

Package installs also add a separate Wayland session:

```
Hyprland (WSF gestures)
```

Select that session in the greeter to start Hyprland with gesture tuning,
without editing login-manager configuration.

The shim only preloads WSF into the compositor process for gesture hooks. Check
activation with:

```
wsf doctor
```

Look for `hyprland gesture preload: active`.

The installer provides `wsf-hyprland`, but it does not edit greetd, SDDM, or
custom session files. Wire the command above into the session launcher used by
your desktop.

For greetd/tuigreet setups that select sessions from the menu, use the installed
session wrapper when WSF is installed system-wide:

```
tuigreet ... --session-wrapper /usr/bin/wsf-session-wrapper
```

This is especially important when `tuigreet --remember-session` is enabled:
tuigreet documents that remembered sessions override `--cmd` on later logins.
`wsf-session-wrapper` leaves non-Hyprland sessions unchanged and injects
`wsf-hyprland` only when the selected command is `Hyprland` or
`start-hyprland`.

Do not hardcode `~/.local/bin/wsf-session-wrapper` in `/etc/greetd/config.toml`.
If that per-user install is removed before the greetd config is reverted, login
can fail because greetd points at a missing wrapper.

For a safer reversible setup, create a wrapper that is independent from WSF:

```
sudo tee /usr/local/bin/wsf-session-wrapper-fallback >/dev/null <<'EOF'
#!/bin/sh
if command -v wsf-session-wrapper >/dev/null 2>&1; then
  exec wsf-session-wrapper "$@"
fi
exec "$@"
EOF
sudo chmod 755 /usr/local/bin/wsf-session-wrapper-fallback
```

Then configure tuigreet with:

```
tuigreet ... --session-wrapper /usr/local/bin/wsf-session-wrapper-fallback
```

If WSF is uninstalled later, the fallback wrapper still exists and launches the
selected session unchanged.

For Hyprland-based OS images, install WSF with the desktop package set and add:

```
exec-once = sh -lc 'if command -v wsf >/dev/null 2>&1; then wsf apply; elif [ -x "$HOME/.local/bin/wsf" ]; then "$HOME/.local/bin/wsf" apply; fi'
```

Keep any static Hyprland `scroll_factor = ...` line commented out so reloads do
not overwrite the WSF value.

For Hyprland 0.55+ Lua configs, package installs also provide:

```
/usr/share/wayland-scroll-factor/hyprland/wsf.lua
```

Load it from `hyprland.lua` if you want WSF to reapply scroll after Lua reloads:

```lua
dofile("/usr/share/wayland-scroll-factor/hyprland/wsf.lua")
```

For per-user installs from `./scripts/install.sh`, use:

```lua
dofile(os.getenv("HOME") .. "/.local/share/wayland-scroll-factor/hyprland/wsf.lua")
```

## Disable

For selective removal of a per-user source installation, go directly to
[Remove a per-user source installation](#remove-a-per-user-source-installation).
The general `disable` command applies to all WSF entries in the user's file.

Before using the commands below, run the **exact executable you intend to use**
without arguments and check that its usage lists `--remove-installation`. The
released 1.0.4 CLI can remove the entire file with `disable`, including other
libraries and settings. If the option is missing, use
[manual recovery](#recover-without-the-cli-or-user-bus).

Run the updated CLI as the affected user, with access to that user's
systemd manager:

```bash
wsf disable
wsf status
```

The updated command preserves unrelated libraries, settings and comments. It
reloads the user manager and checks the resulting `LD_PRELOAD`, including
values imported from a previous session. A nonzero exit means the requested
state could not be verified and the file may already have been updated.
Log out of the graphical session to unload any mapped library.

The default location is `$HOME/.config/environment.d/wayland-scroll-factor.conf`.
If the manager reports an absolute `XDG_CONFIG_HOME`, WSF uses that directory
and checks the legacy location as well. Configure a custom directory in the
manager's startup environment. Setting it only in the shell or through
`systemctl --user set-environment` may leave the generator using its original
directory. WSF reports a mismatch if the reloaded manager does not expose
the configured library. The factor config always uses
`$HOME/.config/wayland-scroll-factor/config`.

An imported `LD_PRELOAD` can take precedence over the generated list. With
a custom configuration directory, `enable` and `repair` check the generated
value when the imported list already contains exactly the same other libraries
in the same order and there are no competing files. WSF leaves the generated
value in effect when it contains the expected entries. If it differs, WSF
preserves the previous value or restores it and checks the result.

## Recover without the CLI or user bus

For a released or unidentified CLI, use these steps before `enable`,
`repair` or `disable` on an existing environment file.

1. As the affected user, inspect the WSF environment file above and any
   administrator-managed `environment.d` entries. Save a copy of the exact
   file outside `environment.d` before editing. Remove only WSF's library
   tokens from the relevant `LD_PRELOAD` assignment. Remove the assignment
   if it contains only WSF. Keep the other libraries, settings and comments.
   If a file is a symlink or managed declaratively, edit the configuration
   that owns it. If both the legacy and the manager directory have WSF
   entries, review both.
2. Run `systemctl --user daemon-reload` and `systemctl --user show-environment`
   as that user. If WSF remains in `LD_PRELOAD`, check for another source of
   the setting first, including `/etc/environment` and other
   `environment.d` files. Once the source is corrected, an old value can
   still be present in the manager's imported environment. If it contains only
   WSF, run `systemctl --user unset-environment LD_PRELOAD`. If it also
   contains other libraries, use `systemctl --user set-environment
   'LD_PRELOAD=libm.so.6:libother.so'` with your actual remaining entries in
   their existing order. The example libraries are placeholders. Reread
   `systemctl --user show-environment` after the change. A value set with
   `set-environment` takes precedence over generated values until cleared
   or until the manager stops.
3. If the bus is unavailable, you can still correct the files. Keep the
   library in place until you can verify the manager from a working login
   or from a new boot. A reboot after correcting the source files clears
   a value carried over by a lingering manager. Log out of sessions and
   close launchers that inherited the removed entry before removing the file.
   Remove any explicit WSF paths you added to shell startup files or custom
   launchers as well.

`wsf repair` can switch a stale entry to the installed library if you want to
keep WSF. WSF leaves ambiguous assignments, linked files and conflicting
external preload settings for you to review.

## Remove a per-user source installation

Exit the graphical session that used WSF, then run the script as the same
user from a login with a working user bus:

```bash
./scripts/uninstall.sh
```

The helper holds the environment lock from verification through removal.
It rechecks the installation after reloading the user manager. If a file
or its directory changed, inspect the reported path before retrying.
If another file appeared during removal and restoring it would overwrite
a newer file, the helper reports where it kept the displaced file.
It checks `lib`, `lib64` and architecture-specific `lib/<triplet>` paths.
If you installed with a different `PREFIX`, pass the same value. If you
supplied a custom Meson `--libdir` outside those layouts, also pass `LIBDIR`,
relative to the prefix or absolute within it. Live preload entries for a
separate installation can stay enabled. Missing absolute WSF paths in the
user file and imported environment are cleared during the same check. A
direct alias to a definitely missing WSF path is cleared from the preload
value while the symlink is preserved. An uncertain destination stops removal
and reports the path to review.

An updated helper can come from the target installation, a build of this
checkout, or another installation on PATH. It can recover an installation
whose CLI or library is already missing. If the user file exactly matches the
old generated format with a single WSF path being deactivated, the helper
keeps it under a unique `.disabled.*` name outside the set of active `.conf`
files. If no compatible helper is available, follow the printed recovery
instructions and build the updated helper without installing it:

```bash
meson setup build
meson compile -C build
./scripts/uninstall.sh
```

The script leaves the installation in place when it cannot verify preload
references. It preserves `$HOME/.config/wayland-scroll-factor/config`.

For an opt-in Hyprland install, also remove any references you added to
`wsf apply`, `wsf.lua`, and the session wrappers in the compositor or
greeter configuration before removing the launchers.

## Remove a system package

For **each user** who enabled the package's copy, verify that it has been
deactivated and end the graphical session that used it. Follow the
[manual recovery steps](#recover-without-the-cli-or-user-bus) when the package
has the old CLI or when the user wants to leave a separate installation enabled.
Users should verify their own manager state. Root
cannot safely deactivate everyone else's environment or clear their
preferences as part of package removal.

Then remove the package with the package manager that installed it:

- Debian and Ubuntu: `sudo apt remove wayland-scroll-factor`.
- Fedora: `sudo dnf remove wayland-scroll-factor`. For an rpm-ostree layered
  install, use `sudo rpm-ostree uninstall wayland-scroll-factor` and reboot.
- Arch: `sudo pacman -R wayland-scroll-factor` or
  `sudo pacman -R wayland-scroll-factor-git`, according to the installed package.
- NixOS: disable `programs.wsf.gnomePreload` in the system configuration and
  rebuild before removing the package or garbage collecting its store path.
  Check each affected user's manager for an imported copy of the old value.

For a system-wide source install, use its original Meson build's uninstall
target after the same per-user checks. The user uninstall script is for a
prefix inside the current user's home.
