# How WSF Works

WSF has one config format and multiple runtime backends. The backend depends on
the compositor.

Config lives at:

```text
~/.config/wayland-scroll-factor/config
```

Typical values:

```ini
scroll_vertical_factor=0.35
scroll_horizontal_factor=0.35
pinch_zoom_factor=1.00
pinch_rotate_factor=1.00
```

The GUI and CLI both write the same config. They do not duplicate input logic.

## Components

- `wsf`: CLI for setting factors, applying live compositor backends, enabling
  GNOME preload, and running diagnostics.
- `wsf-gui`: GTK/libadwaita GUI that calls `wsf`.
- `libwsf_preload.so`: optional preload library that wraps selected libinput
  getter functions.
- `wsf-hyprland`: launcher shim used with `start-hyprland --path` for Hyprland
  gesture tuning.
- `wsf-session-wrapper`: optional greeter/session wrapper that detects selected
  Hyprland sessions and routes them through `wsf-hyprland`.
- `wsf-start-hyprland`: launcher used by the packaged `Hyprland (WSF gestures)`
  session entry.

## GNOME Wayland Flow

GNOME does not expose a native touchpad scroll speed setting. WSF therefore uses
a guarded user-level preload backend.

Activation uses the updated CLI from this checkout. For an existing
environment file created with an older CLI, see
[manual recovery](install.md#recover-without-the-cli-or-user-bus) first.

```bash
wsf enable
```

This writes:

```text
~/.config/environment.d/wayland-scroll-factor.conf
```

with:

```ini
LD_PRELOAD=/path/to/libwsf_preload.so
```

After logout/login, `gnome-shell` starts with that preload in its environment.
The preload library then:

1. Detects the process name.
2. Activates only if the process is `gnome-shell`.
3. Resolves libinput symbols with `dlsym(RTLD_NEXT, ...)`.
4. Scales GNOME/Mutter continuous scroll through
   `libinput_event_pointer_get_scroll_value()`. Mutter 50 uses that path for
   finger scroll and continuous scroll, including continuous scrolling from
   a configured mouse button. Both use the same vertical and horizontal
   factors. The v120 wheel path keeps its original values.
5. Scales pinch zoom/rotate values. For zoom-out with factors above 1,
   scaling the reciprocal keeps the gesture scale positive.
6. Removes WSF from `LD_PRELOAD` after loading so child applications do not
   inherit it. `gnome-session` and `gnome-session-binary` retain the value
   while passing the environment to the user manager that starts Shell.

Once loaded, WSF checks the config file again while handling libinput gesture
events. Factor changes should not require another logout, but they are not a
separate compositor command: test with a new gesture after changing a value.
Logout is only required to load or unload the preload itself.

Change detection uses a non-blocking inotify watch on the config directory, so
a new value is applied from the next scroll or pinch event, even in the middle
of a gesture. Checking the watch costs at most one non-blocking `read()` per
millisecond of input, with no file I/O on the input path. The config is
re-read only after a change is reported. A `stat()` of the config at most every 250 ms remains as a fallback
for cases inotify cannot see, such as edits made from another machine on a
network home.

The CLI serializes updates with a lock, preserves comments and unknown keys,
and replaces the config through an atomic rename. The preload can read a
complete snapshot during an update. A writer stops if it cannot read or lock
the file, or if it encounters a symlink, hard link, or detected external edit.

Config values are parsed with the C numeric locale regardless of the process
locale. This matters because GNOME Shell may run with a locale that uses a
comma decimal separator, while the WSF config format intentionally uses ASCII
decimal values such as `0.0500`.

If the generated environment file is missing, commented out, points to an old
WSF install path, or has not been picked up by `systemd --user`, use the updated
CLI from this checkout. The released 1.0.4 command can rewrite the whole
environment file; use [manual recovery](install.md#recover-without-the-cli-or-user-bus)
when working with that executable and an existing configuration.

```bash
wsf repair
```

`wsf repair` reads the existing literal `LD_PRELOAD` assignment, replaces
stale WSF entries with the installed library, preserves other entries and
directives, and checks the user manager after reloading. See
[recovery](install.md#recover-without-the-cli-or-user-bus) for externally
managed or ambiguous assignments. The library mapping in `wsf status` is
evidence of loading in the reported process. Session identity may be
unavailable, and gesture handling must be checked with a gesture.

## Hyprland Scroll Flow

> Opt-in module: everything below requires a `-Dhyprland=enabled` build; default builds do not include it (see [hyprland.md](hyprland.md)).

Hyprland exposes a native touchpad scroll setting:

```bash
hyprctl keyword input:touchpad:scroll_factor 0.35
```

On Hyprland 0.55+ Lua configurations, the equivalent runtime call is:

```bash
hyprctl eval 'hl.config({ input = { touchpad = { scroll_factor = 0.35 } } })'
```

WSF auto-selects the correct native runtime path for scroll and verifies the
result with `hyprctl getoption input:touchpad:scroll_factor`. This means:

- no preload is needed for scroll;
- changes apply live;
- vertical and horizontal sliders are synchronized because Hyprland exposes one
  shared touchpad scroll factor for both axes.

When a running Hyprland session is detected:

```bash
wsf set 0.35
```

writes the WSF config and applies:

```bash
hyprctl keyword input:touchpad:scroll_factor 0.35
# or, with the Lua config manager:
hyprctl eval 'hl.config({ input = { touchpad = { scroll_factor = 0.35 } } })'
```

`wsf apply` reapplies the saved config to the running Hyprland session. This is
useful at compositor startup because static Hyprland config reloads can
overwrite runtime settings.

Package installs also provide an optional Lua helper:

```lua
dofile("/usr/share/wayland-scroll-factor/hyprland/wsf.lua")
```

The helper calls `wsf apply` when loaded and after `hyprland.start` /
`config.reloaded`, making scroll persistence reload-safe on Lua configurations
without requiring distro-specific code.

## Hyprland Pinch Zoom/Rotate Flow

> Opt-in module: everything below requires a `-Dhyprland=enabled` build; default builds do not include it (see [hyprland.md](hyprland.md)).

Hyprland does not currently expose native general-purpose client settings for
pinch zoom or pinch rotate sensitivity. For those gestures, WSF can use a
targeted preload, but it must be loaded when Hyprland starts.

The recommended public integration is:

```bash
start-hyprland --path "$(command -v wsf-hyprland)" -- --config ~/.config/hypr/hyprland.conf
```

Why this form:

- `start-hyprland` remains the official Hyprland launcher path.
- `wsf-hyprland` is passed as the Hyprland binary path.
- `wsf-hyprland` sets the preload environment and then executes the real
  `Hyprland` binary.
- WSF does not need to patch Hyprland or replace `start-hyprland`.

`wsf-hyprland` sets:

```ini
WSF_TARGETS=Hyprland
WSF_HYPRLAND_GESTURES_ONLY=1
WSF_DEFER_PRUNE_UNTIL_TARGET=1
LD_PRELOAD=/path/to/libwsf_preload.so
```

Then it runs the real `Hyprland`.

When a greeter selects sessions from desktop entries, WSF can also be inserted
with:

```bash
tuigreet ... --session-wrapper /usr/bin/wsf-session-wrapper
```

This matters for tuigreet because `--remember-session` can bypass the default
`--cmd` on later logins. The session wrapper receives the selected command and
only changes `Hyprland` / `start-hyprland` sessions.

Do not hardcode a per-user `~/.local/bin/wsf-session-wrapper` path in system
greeter configuration. If that per-user install is removed, greetd can point at
a missing command and fail to start the selected session. Use the system path
from a package install, or a persistent fallback wrapper under `/usr/local/bin`
that executes the original session unchanged when WSF is not installed.

For package installs, WSF also installs a separate
`Hyprland (WSF gestures)` Wayland session. That session runs
`wsf-start-hyprland`, which uses `start-hyprland --path wsf-hyprland` when
`start-hyprland` exists, and otherwise falls back to `wsf-hyprland`.

Inside the Hyprland process, the preload library:

1. Detects the process name `Hyprland`.
2. Enables gesture hooks.
3. Keeps scroll hooks disabled by default to avoid double scaling, because
   scroll is already handled through Hyprland's native `scroll_factor`.
4. Wraps `libinput_event_gesture_get_scale()` for pinch zoom.
5. Wraps `libinput_event_gesture_get_angle_delta()` for pinch rotate.
6. Removes WSF from `LD_PRELOAD` after the target process has loaded, so child
   applications should not inherit the preload.

Pinch zoom uses this non-destructive mapping:

```text
new_scale = 1.0 + (old_scale - 1.0) * pinch_zoom_factor
```

Pinch rotate uses:

```text
new_angle_delta = old_angle_delta * pinch_rotate_factor
```

Once `wsf doctor` reports the gesture preload as active, changes to
`pinch_zoom_factor` and `pinch_rotate_factor` are picked up live from the config.

## What The Bootstrap Does

The bootstrap/install scripts install files under the selected prefix, normally
`~/.local`:

```text
~/.local/bin/wsf
~/.local/bin/wsf-gui
~/.local/bin/wsf-hyprland
~/.local/bin/wsf-session-wrapper
~/.local/bin/wsf-start-hyprland
~/.local/lib/wayland-scroll-factor/libwsf_preload.so
~/.local/share/wayland-sessions/wayland-scroll-factor-hyprland.desktop
```

They do not automatically rewrite login manager configuration. That is
intentional: greetd, SDDM, TTY scripts, and distribution sessions all wire
Hyprland differently.

If a login manager is configured manually, keep that configuration in sync with
the install type. Per-user `~/.local` wrapper paths are convenient for testing
but are unsafe in persistent system greeter configs unless a fallback wrapper is
used.

For general users, WSF documents the command they need:

```bash
start-hyprland --path "$(command -v wsf-hyprland)" -- ...
```

For a distribution or OS image, the package/session can integrate that command
directly.

## Safety Model

- WSF never uses `/etc/ld.so.preload`.
- GNOME preload is per-user via `~/.config/environment.d`.
- Hyprland gesture preload is launch-scoped through `wsf-hyprland`.
- The preload library is a no-op outside configured targets.
- Mouse wheel scroll is not scaled.
- On Hyprland, preload scroll hooks are disabled by default.
- WSF prunes its own `LD_PRELOAD` entry after loading to reduce inherited
  preload problems in child processes.

## Verification

Run:

```bash
wsf doctor
```

Expected Hyprland gesture-ready lines:

```text
hyprland library mapped: yes
hyprland WSF_TARGETS: Hyprland
hyprland WSF_HYPRLAND_GESTURES_ONLY: 1
hyprland gesture preload: active
runtime gesture reload: active via Hyprland gestures-only preload
```

Expected Hyprland launch recommendation:

```text
hyprland WSF launcher: /home/user/.local/bin/wsf-hyprland
start-hyprland: /usr/bin/start-hyprland
hyprland launch recommendation: start-hyprland --path /home/user/.local/bin/wsf-hyprland -- ...
```
