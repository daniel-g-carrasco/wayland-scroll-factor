# Wayland Scroll Factor

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

<p align="center">
  <img src="data/icons/hicolor/512x512/apps/io.github.danielgrasso.WaylandScrollFactor.png"
       alt="Wayland Scroll Factor icon" width="150" height="150">
</p>

<p align="center">
  <b>Tune touchpad scroll and gesture sensitivity on Wayland.</b><br>
  Built for GNOME Wayland.<br>
  <i>Current release: 1.0.5.</i>
</p>

---

## What WSF Does

Wayland Scroll Factor, or WSF, adjusts touchpad gesture sensitivity when the
desktop does not expose enough controls.

It can tune:

- two-finger vertical and horizontal scroll;
- pinch zoom;
- pinch rotate.

WSF is designed to be reversible. It does not use `/etc/ld.so.preload`, and it
does not patch GNOME, libinput, or your kernel.

## Desktop Support

| Desktop | Status | Notes |
| --- | --- | --- |
| GNOME Wayland | Supported | Uses a guarded preload backend loaded into `gnome-shell`. |
| Hyprland | Opt-in module, unsupported | Disabled by default; build with `-Dhyprland=enabled`. See [docs/hyprland.md](docs/hyprland.md). |
| KDE Plasma / KWin | Not yet | Planned, but not implemented. |
| wlroots compositors | Not yet | Planned, but compositor-specific behavior still needs work. |
| X11 | Not a target | WSF is designed for Wayland compositors. |

## Install

### Arch Linux / AUR

Stable release:

```bash
yay -S wayland-scroll-factor
```

Latest Git build:

```bash
yay -S wayland-scroll-factor-git
```

Use `wayland-scroll-factor` for normal installs. Use
`wayland-scroll-factor-git` only when you want the latest `main` branch before
the next release.

### Fedora Workstation / Fedora Spins

WSF is available from COPR:

```bash
sudo dnf install dnf-plugins-core
sudo dnf copr enable daniel-g-carrasco/wayland-scroll-factor
sudo dnf install wayland-scroll-factor
```

### Fedora Atomic Desktops

For Silverblue, Kinoite, Sway Atomic, Budgie Atomic, bootc-based images, or
derived systems, add the COPR repo file and layer the package:

```bash
fedora_version="$(rpm -E %fedora)"

sudo curl -fsSL \
  -o /etc/yum.repos.d/daniel-g-carrasco-wayland-scroll-factor.repo \
  "https://copr.fedorainfracloud.org/coprs/daniel-g-carrasco/wayland-scroll-factor/repo/fedora-${fedora_version}/daniel-g-carrasco-wayland-scroll-factor-fedora-${fedora_version}.repo"

sudo rpm-ostree refresh-md
sudo rpm-ostree install wayland-scroll-factor
systemctl reboot
```

Atomic users who build their own image can instead include the same COPR repo
and package in the image recipe.

### Debian / Ubuntu

There is not an official apt repository yet. For now, install the `.deb` from
the latest GitHub Release:

```bash
version="1.0.5"
curl -LO "https://github.com/daniel-g-carrasco/wayland-scroll-factor/releases/download/v${version}/wayland-scroll-factor_${version}-1_amd64.deb"
sudo apt install "./wayland-scroll-factor_${version}-1_amd64.deb"
```

The release `.deb` is built for `amd64` and requires glibc 2.38 or newer.
Use Debian 13 or Ubuntu 24.04 or later. On Debian 12 and Ubuntu 22.04,
[build from source](docs/install.md).

### NixOS via Flake

The project is available via a Nix flake from this repository. Add it to your flake.nix file like so

```nix

{
  description = "WSF Flake";
  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.05";
    wsf = {
      url = "github:daniel-g-carrasco/wayland-scroll-factor";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };
  outputs = { nixpkgs, wsf, ... }: {
    nixosConfigurations.nixos = nixpkgs.lib.nixosSystem {
      system = "x86_64-linux";
      modules = [
        wsf.nixosModules.default
        { programs.wsf.enable = true; }
        ./configuration.nix # The rest of your configuration
      ];
    };
  };
}

```


### openSUSE, Gentoo, And Other Distros

Use the source install for now. Package names for build dependencies are listed
in [docs/dependencies.md](docs/dependencies.md).

One-shot source install:

```bash
curl -fsSL https://raw.githubusercontent.com/daniel-g-carrasco/wayland-scroll-factor/main/scripts/bootstrap.sh | bash
```

Manual source install:

```bash
git clone https://github.com/daniel-g-carrasco/wayland-scroll-factor.git
cd wayland-scroll-factor
meson setup build --prefix="$HOME/.local"
meson compile -C build
meson install -C build
```

The source installer writes under `~/.local`. It does not edit system login
manager configuration.

## Basic Use

Set the main scroll factor:

```bash
wsf set 0.35
```

Set individual factors:

```bash
wsf set \
  --scroll-vertical 0.35 \
  --scroll-horizontal 0.35 \
  --pinch-zoom 1.00 \
  --pinch-rotate 1.00
```

Inspect the current configuration:

```bash
wsf get
wsf status
wsf doctor
```

Open the GUI:

```bash
wsf-gui
```

<p align="center">
  <img src="docs/screenshots/gui.png" alt="WSF GUI screenshot" width="760">
</p>

## GNOME Wayland

GNOME support uses a per-user preload backend.

The commands below assume the updated CLI from this checkout. Run your chosen
`wsf` executable without arguments to check that its usage lists
`--remove-installation`. In the released 1.0.4 CLI, `enable`, `repair` and
`disable` can replace or remove the entire environment file. If you have that
CLI and an existing WSF environment file, follow the
[manual recovery steps](docs/install.md#recover-without-the-cli-or-user-bus)
before changing the preload.

Enable it:

```bash
wsf set 0.35
wsf enable
```

Then log out and log back in.

After WSF is loaded into `gnome-shell`, later factor changes are re-read during
new handled gesture events. Changing factors should not require another logout,
but enabling or disabling the preload still does.

If diagnostics show a stale or missing preload setup:

```bash
wsf repair
```

To disable all WSF entries from the user configuration, use the same verified
CLI. To remove just one source installation, follow the section below instead.

```bash
wsf disable
```

Then log out and log back in.

## Hyprland (Opt-in Module)

Hyprland support is no longer part of the supported product: nobody was using
it and it has no maintainer coverage. The code remains available as an
unsupported opt-in module for anyone who wants it:

```bash
meson setup build -Dhyprland=enabled
```

That restores the native scroll backend, the gesture preload session and the
Lua helper exactly as they were. Default builds carry no Hyprland behavior and
install no Hyprland files. Details and caveats: [docs/hyprland.md](docs/hyprland.md).

## Configuration

WSF stores user settings here:

```text
~/.config/wayland-scroll-factor/config
```

Supported keys:

```ini
scroll_vertical_factor=0.35
scroll_horizontal_factor=0.35
pinch_zoom_factor=1.00
pinch_rotate_factor=1.00
```

The legacy `factor=...` key is still accepted for scroll settings.

## Disable and remove

For a source installation under your home directory, exit the graphical session
and run the updated `./scripts/uninstall.sh` from the source checkout. It
preserves your factor preferences and can leave a separate installation enabled.
Use the [removal and recovery instructions](docs/install.md#disable) for system
packages, older executables, or an unreachable user manager.

## Documentation

- [Install details](docs/install.md)
- [Dependencies](docs/dependencies.md)
- [Hyprland opt-in module](docs/hyprland.md)
- [How WSF works](docs/how-it-works.md)
- [Troubleshooting](docs/troubleshooting.md)
- [Testing](docs/testing.md)
- [Packaging](docs/packaging.md)
- [Fedora COPR publishing](docs/copr.md)

## Project Status

WSF is a small open-source tool built around practical desktop behavior. As of
1.0.0 it is a stable, GNOME-focused product: the preload backend has been in
daily use for months and the GUI follows current GNOME HIG. Hyprland support
survives as an unsupported opt-in build module.
