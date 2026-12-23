#!/usr/bin/env bash
set -euo pipefail

PREFIX="$(realpath -m -- "${PREFIX:-$HOME/.local}")"
USER_HOME="$(realpath -e -- "$HOME")"
if (( EUID == 0 )) || [[ "$PREFIX" != "$USER_HOME/"* ]]; then
  echo "This script removes a source installation under your own HOME. For packages, deactivate WSF in each affected user session before using the package manager." >&2
  exit 1
fi

shopt -s nullglob
libraries=(
  "$PREFIX"/lib/wayland-scroll-factor/libwsf_preload.so
  "$PREFIX"/lib64/wayland-scroll-factor/libwsf_preload.so
  "$PREFIX"/lib/*/wayland-scroll-factor/libwsf_preload.so
)
if [[ -n ${LIBDIR:-} ]]; then
  [[ "$LIBDIR" == /* ]] || LIBDIR="$PREFIX/$LIBDIR"
  LIBDIR="$(realpath -m -- "$LIBDIR")"
  if [[ "$LIBDIR" != "$PREFIX/"* ]]; then
    echo "LIBDIR must be inside PREFIX." >&2
    exit 1
  fi
  libraries+=("$LIBDIR"/wayland-scroll-factor/libwsf_preload.so)
fi

recovery() {
  cat >&2 <<'HELP'
Use an updated uninstall script and a CLI that lists --remove-installation in its usage.
The released 1.0.4 'wsf disable' can remove the entire environment file. Do not run it
if there are other libraries or settings to keep. From the updated source checkout,
you can build the helper without installing it:

  meson setup build
  meson compile -C build
  ./scripts/uninstall.sh

For manual recovery, first inspect the user manager and the environment files:

  systemctl --user show-environment
  ls -la -- "$HOME/.config/environment.d"

Also inspect environment.d under XDG_CONFIG_HOME if the manager reports it.
For an ordinary file in the default location, you can back it up before editing:

  backup=$(mktemp -d "$HOME/wsf-recovery.XXXXXX")
  cp -p -- "$HOME/.config/environment.d/wayland-scroll-factor.conf" "$backup/"

For a different manager directory, choose its actual file. In a user-owned
configuration, remove only WSF's tokens from LD_PRELOAD, preserving other
libraries, settings and comments. For a linked or managed file, correct its
source. Then run:

  systemctl --user daemon-reload
  systemctl --user show-environment

If the setting is still present, inspect its source before changing any imported
value. Keep libraries in place while their references or the state of the user
manager are uncertain.
HELP
}

supports_removal() {
  local usage
  [[ -f "$1" && -x "$1" ]] || return 1
  usage="$("$1" 2>&1 || true)"
  [[ "$usage" == *--remove-installation* ]]
}

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
mapfile -t path_candidates < <(type -aP wsf || true)
wsf=''
for candidate in "$PREFIX/bin/wsf" "${BUILD_DIR:-$ROOT/build}/tools/wsf" "${path_candidates[@]}"; do
  if supports_removal "$candidate"; then
    wsf="$candidate"
    break
  fi
done

if [[ -z "$wsf" ]]; then
  echo "Files retained. No compatible WSF removal helper was found." >&2
  recovery
  exit 1
fi
if ! "$wsf" disable --remove-installation "$PREFIX" "${libraries[@]}"; then
  echo "Removal did not complete." >&2
  recovery
  exit 1
fi

if [[ -d "$PREFIX/share/applications" ]] && command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database "$PREFIX/share/applications" || true
fi
if [[ -f "$PREFIX/share/icons/hicolor/index.theme" ]] && command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q "$PREFIX/share/icons/hicolor" || true
fi

echo "Removed WSF files from $PREFIX. Saved preferences were retained."
