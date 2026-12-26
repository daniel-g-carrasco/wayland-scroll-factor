"""Exercise the actual GTK window using a private Broadway socket."""

from contextlib import contextmanager
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from isolated import isolated_environment

SOURCE, CLI, LIBRARY, READER = (Path(arg).resolve() for arg in sys.argv[1:5])
LEGACY_CLI = os.environ.get("WSF_TEST_LEGACY_CLI")
BROADWAY = sys.argv[5] if len(sys.argv) > 5 else shutil.which("gtk4-broadwayd")
del sys.argv[1:]


class GuiRegressions(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_area = tempfile.TemporaryDirectory(prefix="wsf-gui-")
        cls.addClassCleanup(test_area.cleanup)
        cls.root = Path(test_area.name)
        cls.env = isolated_environment(cls.root, LIBRARY)
        cls.env.update(
            GDK_BACKEND="broadway", BROADWAY_DISPLAY=":55", GTK_A11Y="none",
            GSK_RENDERER="cairo", PYTHONDONTWRITEBYTECODE="1",
        )
        saved_env = os.environ.copy()
        cls.addClassCleanup(os.environ.update, saved_env)
        cls.addClassCleanup(os.environ.clear)
        os.environ.clear()
        os.environ.update(cls.env)
        runtime = Path(cls.env["XDG_RUNTIME_DIR"])
        with open(cls.root / "broadway.log", "w+") as log:
            server = subprocess.Popen(
                [BROADWAY, f"--unixsocket={runtime / 'http'}", ":55"],
                env=cls.env, stdout=log, stderr=subprocess.STDOUT,
            )

            def stop_server():
                if server.poll() is None:
                    server.terminate()
                    server.wait(timeout=5)

            cls.addClassCleanup(stop_server)
            for _ in range(100):
                if (runtime / "broadway56.socket").exists() or server.poll() is not None:
                    break
                time.sleep(0.03)
            if not (runtime / "broadway56.socket").exists():
                log.seek(0)
                raise RuntimeError(log.read() or "Broadway did not create its private socket")

        gui = cls.root / "wsf_gui.py"
        cls.cli = cls.root / "wsf"
        shutil.copyfile(SOURCE, gui)
        shutil.copy2(CLI, cls.cli)
        spec = importlib.util.spec_from_file_location("wsf_gui", gui)
        cls.gui = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.gui)
        cls.app = cls.gui.WsfApp()
        cls.app.set_flags(cls.gui.Gio.ApplicationFlags.NON_UNIQUE)
        if not cls.app.register():
            raise RuntimeError("Could not register the isolated GTK application")
        print(f"GTK {cls.gui.Gtk.get_major_version()}.{cls.gui.Gtk.get_minor_version()}, "
              f"libadwaita {cls.gui.Adw.get_major_version()}.{cls.gui.Adw.get_minor_version()}")

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="case-", dir=self.root)
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)
        self.env_for_case = isolated_environment(self.home, LIBRARY) | {
            name: self.env[name] for name in
            ("GDK_BACKEND", "BROADWAY_DISPLAY", "GTK_A11Y", "GSK_RENDERER", "XDG_RUNTIME_DIR")
        }
        os.environ.clear()
        os.environ.update(self.env_for_case)

    def cli_factor(self, key):
        data = subprocess.check_output([self.cli, "status", "--json"], text=True, timeout=5)
        return json.loads(data)["saved_factors"][f"{key}_factor"]

    def window(self, cli=None):
        window = self.gui.WsfWindow(self.app)
        self.assertEqual(window._cli_path, str(cli or self.cli))
        self.addCleanup(window.destroy)
        self.toasts = []
        add_toast = window._toast_overlay.add_toast

        def record_toast(toast):
            self.toasts.append(toast.get_title())
            self.last_toast = toast
            add_toast(toast)

        window._toast_overlay.add_toast = record_toast
        window.present()
        context = self.gui.GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        return window

    def change(self, window, key, value):
        window._sliders[key]["adjustment"].set_value(value)

    def test_close_saves_pending_edits(self):
        window = self.window()
        self.change(window, "scroll_vertical", 0.35)
        self.change(window, "scroll_horizontal", 0.65)
        window.close()
        self.assertEqual(self.cli_factor("scroll_vertical"), 0.35)
        self.assertEqual(self.cli_factor("scroll_horizontal"), 0.65)
        self.assertIn("WSF is off", self.toasts[-1])

    def test_close_commits_spin_text_and_keeps_untouched_precision(self):
        subprocess.run(
            [self.cli, "set", "--scroll-horizontal", "0.6543"],
            check=True, env=os.environ.copy(), timeout=5,
        )
        window = self.window()
        spin = window._sliders["scroll_vertical"]["spin"]
        spin.grab_focus()
        spin.set_text("0.38")
        self.assertEqual(spin.get_value(), 1)
        self.assertEqual(window._sliders["scroll_horizontal"]["spin"].get_text(), "0.65")
        window.close()
        self.assertEqual(self.cli_factor("scroll_vertical"), 0.38)
        self.assertEqual(self.cli_factor("scroll_horizontal"), 0.6543)

    def test_error_resets_switch_and_failed_factor(self):
        os.environ["WSF_LIB_PATH"] = str(self.home / LIBRARY.name)
        window = self.window()
        window._enable_setter(True)
        self.assertFalse(window._enable_getter())
        self.assertIn("Library not found", self.toasts[-1])

        config = self.home / ".config/wayland-scroll-factor"
        config.mkdir(parents=True, exist_ok=True)
        (config / "config.lock").symlink_to(self.home / "outside")
        self.change(window, "scroll_vertical", 0.35)
        self.assertFalse(window._flush_factors())
        self.assertIn("Failed to write config", self.toasts[-1])
        self.assertIsNone(self.last_toast.get_button_label())
        self.assertEqual(window._sliders["scroll_vertical"]["adjustment"].get_value(), 1)

    def test_legacy_path_cli_leaves_factors_and_preload_read_only(self):
        config = self.home / ".config/wayland-scroll-factor/config"
        config.parent.mkdir(parents=True)
        original = b"# keep this comment\nfactor=1.0000\nextra_setting=demo\n"
        config.write_bytes(original)

        legacy = self.home / "legacy-bin/wsf"
        legacy.parent.mkdir()
        if LEGACY_CLI:
            legacy.symlink_to(LEGACY_CLI)
        else:
            legacy.write_text(
                "#!/bin/sh\n"
                'case "$1" in\n'
                'version) echo "wayland-scroll-factor 1.0.4" ;;\n'
                "status) echo '{\"enabled\":false,\"factors\":{}}' ;;\n"
                'set) echo factor=0.38 >"$HOME/.config/wayland-scroll-factor/config" ;;\n'
                '*) echo unexpected >"$HOME/unexpected-mutation" ;;\n'
                'esac\n'
            )
            legacy.chmod(0o700)

        os.environ["PATH"] = f"{legacy.parent}:{os.environ['PATH']}"
        with patch.object(self.gui, "__file__", str(self.home / "standalone_gui.py")):
            window = self.window(legacy)
        key = "scroll_vertical"
        slider = window._sliders[key]
        row_was_sensitive = slider["row"].get_sensitive()
        window._enable_setter(True)
        slider["spin"].set_text("0.38")
        window.close()

        self.assertEqual(config.read_bytes(), original)
        self.assertFalse((self.home / "unexpected-mutation").exists())
        self.assertFalse((self.home / ".config/environment.d").exists())
        self.assertFalse(row_was_sensitive)
        self.assertIn("Update wsf", slider["row"].get_subtitle())
        self.assertIn("Update wsf", window._enabled_row.get_subtitle())

    def test_configured_but_reload_failed_is_reported(self):
        window = self.window()
        os.environ["MOCK_RELOAD_FAIL"] = "1"
        window._enable_setter(True)
        self.assertTrue(window._enable_getter())
        self.assertIn("needs review", window._enabled_row.get_subtitle())
        self.assertIn("could not be verified", self.toasts[-1])

    def test_displays_saved_value_with_process_override(self):
        os.environ["WSF_SCROLL_VERTICAL_FACTOR"] = "1.9"
        window = self.window()
        self.assertEqual(window._sliders["scroll_vertical"]["adjustment"].get_value(), 1)
        self.change(window, "scroll_vertical", 0.35)
        self.assertTrue(window._flush_factors())
        self.assertEqual(self.cli_factor("scroll_vertical"), 0.35)
        self.assertEqual(window._sliders["scroll_vertical"]["adjustment"].get_value(), 0.35)
        self.assertIn("WSF is off", self.toasts[-1])

    def test_saving_with_preload_off_offers_to_turn_it_on(self):
        window = self.window()
        self.assertIn("no effect until you turn this on", window._enabled_row.get_subtitle())
        self.change(window, "scroll_vertical", 0.35)
        self.assertTrue(window._flush_factors())
        self.assertEqual(self.toasts[-1], "Saved, but WSF is off.")
        self.assertEqual(self.last_toast.get_button_label(), "Turn On")

        self.last_toast.emit("button-clicked")
        data = subprocess.check_output([self.cli, "status", "--json"], text=True, timeout=5)
        self.assertTrue(json.loads(data)["enabled"])
        self.assertTrue(window._enable_getter())
        self.assertEqual(
            self.toasts[-1], "Preload available. Log out and back in to load it."
        )
        self.assertIsNone(self.last_toast.get_button_label())

    def test_saving_with_preload_on_asks_for_a_new_login(self):
        subprocess.run([self.cli, "enable"], check=True, capture_output=True, timeout=5)
        window = self.window()
        self.assertEqual(window._enabled_row.get_subtitle(), "Available for the next login")
        self.change(window, "scroll_vertical", 0.35)
        self.assertTrue(window._flush_factors())
        self.assertIn("Log out and back in", self.toasts[-1])
        self.assertIsNone(self.last_toast.get_button_label())

    def test_unknown_or_hyprland_state_is_not_reported_as_off(self):
        window = self.window()
        self.assertTrue(window._preload_off)
        for change in (
            {"user_manager_readable": False}, {"env_file_error": True},
            {"hyprland": {"running": True}},
        ):
            with self.subTest(change), patch.object(window, "_status", window._status | change):
                self.assertFalse(window._preload_off)

    @contextmanager
    def mapped_shell(self, **extra_env):
        env = os.environ.copy() | {"LD_PRELOAD": str(LIBRARY)} | extra_env
        with subprocess.Popen(
            [READER], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env
        ) as shell:
            self.assertEqual(shell.stdout.readline().strip(), "(none)")
            yield
            shell.stdin.close()
            self.assertEqual(shell.wait(timeout=5), 0)

    def test_disabled_preload_still_mapped_in_this_session_is_not_off(self):
        with self.mapped_shell():
            window = self.window()
            self.assertEqual(
                window._enabled_row.get_subtitle(), "GNOME Shell still has WSF mapped"
            )
            self.change(window, "scroll_vertical", 0.35)
            self.assertTrue(window._flush_factors())
            self.assertEqual(self.toasts[-1], "Saved.")
            self.assertIsNone(self.last_toast.get_button_label())

    def test_reports_override_in_mapped_shell_of_this_session(self):
        with self.mapped_shell(WSF_SCROLL_VERTICAL_FACTOR="1.9"):
            window = self.window()
            self.assertIn("Overridden", window._sliders["scroll_vertical"]["row"].get_subtitle())
            self.change(window, "scroll_vertical", 0.35)
            self.assertTrue(window._flush_factors())
            self.assertEqual(self.cli_factor("scroll_vertical"), 0.35)
            self.assertIn("environment overrides", self.toasts[-1])
            self.assertIsNone(self.last_toast.get_button_label())


if __name__ == "__main__":
    unittest.main(verbosity=2)
