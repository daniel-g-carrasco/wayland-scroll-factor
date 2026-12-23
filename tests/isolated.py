"""Environment shared by the offscreen and CLI fixtures."""

import os
import shutil
from pathlib import Path

HERE = Path(__file__).resolve().parent


def isolated_environment(home, library):
    excluded = {
        "LD_PRELOAD", "DBUS_SESSION_BUS_ADDRESS", "DISPLAY", "WAYLAND_DISPLAY",
        "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "XDG_SESSION_TYPE",
        "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "HYPRLAND_INSTANCE_SIGNATURE",
        "XDG_SESSION_ID", "GDK_BACKEND", "BROADWAY_DISPLAY", "GTK_PATH", "GTK_MODULES",
        "PREFIX", "LIBDIR", "BUILD_DIR", "BASH_ENV", "ENV",
    }
    env = {
        name: value for name, value in os.environ.items()
        if name not in excluded and not name.startswith(("WSF_", "MOCK_"))
    }
    runtime = home / "runtime"
    runtime.mkdir(mode=0o700)
    commands = home / "commands"
    commands.mkdir()
    for name in ("awk", "bash", "cat", "dirname", "python3", "realpath"):
        executable = shutil.which(name, path=os.defpath)
        if executable is None:
            raise RuntimeError(f"Missing test prerequisite: {name}")
        (commands / name).symlink_to(executable)
    env.update(
        HOME=str(home), WSF_TEST_HOME=str(home), XDG_RUNTIME_DIR=str(runtime),
        XDG_SESSION_ID=f"wsf-test-{home.name}", PATH=f"{HERE}{os.pathsep}{commands}",
        XDG_DATA_HOME=str(home / "data"), XDG_CACHE_HOME=str(home / "cache"),
        XDG_STATE_HOME=str(home / "state"), GSETTINGS_BACKEND="memory",
        WSF_LIB_PATH=str(library), BUILD_DIR=str(home / "build"),
    )
    if generator := os.environ.get("WSF_TEST_GENERATOR"):
        env["WSF_TEST_GENERATOR"] = generator
    return env
