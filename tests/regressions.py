"""Regression tests for the shipped CLI, preload, and user uninstall script."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager, ExitStack
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

from isolated import isolated_environment

HERE = Path(__file__).resolve().parent
UNINSTALL = HERE.parent / "scripts/uninstall.sh"
CLI, LIBRARY, READER = map(lambda value: Path(value).resolve(), sys.argv[1:4])
HYPRLAND = sys.argv[4] == "hyprland"
del sys.argv[1:5]


class Regressions(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="wsf-")
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)
        self.env = isolated_environment(self.home, LIBRARY)
        self.env_file = self.home / ".config/environment.d/wayland-scroll-factor.conf"
        self.config = self.home / ".config/wayland-scroll-factor/config"

    def run_command(self, command, *, ok=True, **extra_env):
        result = subprocess.run(
            command, env=self.env | extra_env, text=True, capture_output=True, timeout=15
        )
        self.assertEqual(result.returncode, 0 if ok else 1, (command, result.stdout, result.stderr))
        return result

    def wsf(self, *args, **kwargs):
        return self.run_command([CLI, *args], **kwargs)

    def manager(self, *args):
        return self.run_command([HERE / "systemctl", "--user", *args]).stdout

    def status(self, **env):
        return json.loads(self.wsf("status", "--json", **env).stdout)

    def get_factors(self, **env):
        return json.loads(self.wsf("get", "--json", **env).stdout)

    def write(self, file, text):
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text)

    @contextmanager
    def reader(self, **extra_env):
        """Run the event reader and yield a function that samples every getter."""
        with (self.home / "reader.log").open("w") as log, subprocess.Popen(
            [READER], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log, text=True,
            env=self.env | {"LD_PRELOAD": f"{LIBRARY}:libm.so.6", "WSF_DEBUG": "1"} | extra_env,
        ) as process:
            self.assertEqual(process.stdout.readline().strip(), "libm.so.6")

            def input_sample(scale):
                # The preload checks its watch at most once per millisecond.
                time.sleep(0.002)
                process.stdin.write(f"{scale}\n")
                process.stdin.flush()
                return [float(value) for value in process.stdout.readline().split()]

            yield input_sample
            process.stdin.close()
            self.assertEqual(process.wait(timeout=5), 0)

    def reload_count(self):
        return (self.home / "reader.log").read_text().count("reloaded factors")

    @contextmanager
    def hidden_from_stat(self):
        """Keep the config mtime across a change, so that only inotify can report it."""
        mtime = self.config.stat().st_mtime_ns
        yield
        os.utime(self.config, ns=(mtime, mtime))

    def test_enable_disable_repair_preserve_content(self):
        self.write(self.env_file, "# LD_PRELOAD=ignored\n; comment\nWSF_DEBUG=1\n")
        self.assertFalse(self.status()["enabled"])
        self.assertFalse(json.loads(self.wsf("doctor", "--json").stdout)["enabled"])
        old = "/missing/wayland-scroll-factor/libwsf_preload.so"
        self.write(
            self.env_file,
            f'# Keep this\n  LD_PRELOAD = "{LIBRARY}:{old} libm.so.6"\nWSF_DEBUG=1\n',
        )
        self.assertFalse(self.status()["preload_configured_matches"])
        self.wsf("repair")
        expected = f"# Keep this\nLD_PRELOAD={LIBRARY}:libm.so.6\nWSF_DEBUG=1\n"
        self.assertEqual(self.env_file.read_text(), expected)
        self.wsf("enable", LD_PRELOAD="libc.so.6")
        self.assertEqual(self.env_file.read_text(), expected)
        self.assertTrue(self.status()["preload_available"])
        self.wsf("disable")
        self.assertEqual(self.env_file.read_text(), "# Keep this\nLD_PRELOAD=libm.so.6\nWSF_DEBUG=1\n")
        self.assertFalse(self.status()["enabled"])

    def test_import_survives_reload_and_is_reconciled_without_other_variable_loss(self):
        # Emulate the standard Debian environment.d link and missing optional directories.
        standard = self.home / "system" / "environment"
        self.write(standard, "")
        env_dir = self.env_file.parent
        env_dir.mkdir(parents=True)
        (env_dir / "99-environment.conf").symlink_to(standard)
        (env_dir / "40-masked.conf").symlink_to("/dev/null")

        self.wsf("enable")
        self.manager("set-environment", f"LD_PRELOAD=libm.so.6:{LIBRARY}", "TEST_NAME=keep_me")
        self.manager("daemon-reload")
        self.assertIn(f"LD_PRELOAD=libm.so.6:{LIBRARY}", self.manager("show-environment"))

        self.wsf("disable")
        env = self.manager("show-environment")
        self.assertIn("LD_PRELOAD=libm.so.6\n", env)
        self.assertIn("TEST_NAME=keep_me\n", env)
        self.assertNotIn(str(LIBRARY), env)
        self.assertFalse(self.env_file.exists())
        self.wsf("enable")
        self.assertTrue(self.status()["preload_available"])
        self.assertEqual(self.status()["user_manager_ld_preload"], f"{LIBRARY}:libm.so.6")
        self.assertIn("TEST_NAME=keep_me\n", self.manager("show-environment"))

        self.write(self.env_file, f"LD_PRELOAD={LIBRARY}:libm.so.6\n")
        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        self.assertFalse(self.status()["preload_available"])
        self.wsf("repair")
        self.assertEqual(self.status()["user_manager_ld_preload"], f"{LIBRARY}:libm.so.6")
        self.assertIn("TEST_NAME=keep_me\n", self.manager("show-environment"))

    def test_imported_stale_entry_no_foreign_libraries(self):
        self.manager("set-environment", "LD_PRELOAD=/stale/libwsf_preload.so")
        self.wsf("repair")
        self.assertEqual(self.status()["user_manager_ld_preload"], str(LIBRARY))
        self.manager("set-environment", f"LD_PRELOAD={LIBRARY}")
        self.wsf("disable")
        self.assertIsNone(self.status()["user_manager_ld_preload"])

    def test_managed_external_value_and_reload_errors(self):
        external = self.env_file.with_name("99-administrator.conf")
        external_value = f"LD_PRELOAD={LIBRARY}:libm.so.6\nOTHER=1\n"
        self.write(external, external_value)
        self.manager("daemon-reload")
        self.wsf("enable", ok=False)
        self.wsf("disable", ok=False)
        self.assertFalse(self.env_file.exists())
        self.assertEqual(external.read_text(), external_value)
        self.assertTrue(self.status()["preload_available"])
        external.unlink()

        self.manager("daemon-reload")
        self.wsf("enable")
        self.manager("set-environment", f"LD_PRELOAD={LIBRARY}:libm.so.6")
        failed = self.wsf("disable", ok=False, MOCK_RELOAD_FAIL="1")
        self.assertIn("could not be verified", failed.stderr)
        self.assertFalse(self.status()["preload_configured"])
        self.assertTrue(self.status()["preload_available"])
        self.wsf("disable", ok=False, MOCK_WRITE_FAIL="1")
        self.assertEqual(self.status()["user_manager_ld_preload"], f"{LIBRARY}:libm.so.6")
        self.wsf("disable")
        self.assertFalse(self.status()["preload_available"])
        self.wsf("enable", ok=False, MOCK_BUS_FAIL="1")
        state = self.status(MOCK_BUS_FAIL="1")
        self.assertTrue(state["preload_configured"])
        self.assertFalse(state["user_manager_readable"])

    def test_reject_ambiguous_environment_and_library_path(self):
        for content in (
            f"LD_PRELOAD=${{LD_PRELOAD}}:{LIBRARY}\n",
            f"LD_PRELOAD={LIBRARY}\nLD_PRELOAD=libm.so.6\n",
            f"OTHER='open quote\nLD_PRELOAD={LIBRARY}\nclose'\n",
        ):
            with self.subTest(content=content):
                self.write(self.env_file, content)
                self.wsf("disable", ok=False)
                self.assertEqual(self.env_file.read_text(), content)
        self.env_file.unlink()
        alternate = self.home / "with spaces" / LIBRARY.name
        self.write(alternate, "")
        self.wsf("enable", ok=False, WSF_LIB_PATH=str(alternate))
        self.assertFalse(self.env_file.exists())
        self.env_file.symlink_to(alternate)
        self.wsf("enable", ok=False)
        self.assertTrue(self.env_file.is_symlink())

    def test_disable_recognizes_an_old_library_alias(self):
        alias = self.home / "old-name.so"
        alias.symlink_to(LIBRARY)
        self.write(self.env_file, f"LD_PRELOAD={alias}:libm.so.6\n")
        self.manager("daemon-reload")
        self.assertTrue(self.status()["preload_configured"])
        self.wsf("disable")
        self.assertEqual(self.env_file.read_text(), "LD_PRELOAD=libm.so.6\n")

    def test_manager_xdg_home_and_legacy_location(self):
        shell_config = self.home / "shell"
        self.wsf("enable", XDG_CONFIG_HOME=str(shell_config))
        self.assertFalse(shell_config.exists())
        self.assertTrue(self.env_file.is_file())

        manager_config = self.home / "config with spaces"
        manager_config.mkdir()
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}")
        self.assertTrue(self.status()["preload_legacy_configured"])
        self.wsf("disable")
        self.assertFalse(self.env_file.exists())
        self.wsf("enable")
        selected = manager_config / "environment.d" / self.env_file.name
        self.assertEqual(self.status()["env_file"], str(selected))
        self.assertTrue(selected.exists())
        self.assertTrue(self.status()["preload_available"])

    def test_status_distinguishes_two_existing_preload_files(self):
        manager_config = self.home / "manager"
        selected = manager_config / "environment.d" / self.env_file.name
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}")
        for current, legacy in ((True, False), (False, True), (True, True)):
            with self.subTest(current=current, legacy=legacy):
                for path, enabled in ((selected, current), (self.env_file, legacy)):
                    self.write(path, f"LD_PRELOAD={LIBRARY if enabled else 'libm.so.6'}\n")
                state = self.status()
                self.assertEqual(state["preload_configured_matches"], current)
                self.assertEqual(state["preload_other_libraries"], not current)
                self.assertEqual(state["preload_legacy_configured"], legacy)

    def test_manager_dollar_quotes_are_literal_for_bracketed_paths(self):
        manager_config = self.home / "config[1]"
        manager_config.mkdir()
        library = self.home / "lib[1]" / LIBRARY.name
        library.parent.mkdir()
        shutil.copyfile(LIBRARY, library)
        self.env["MOCK_DOLLAR_QUOTES"] = "1"
        self.env["WSF_LIB_PATH"] = str(library)
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}/")
        self.assertIn(f"XDG_CONFIG_HOME=$'{manager_config}/'", self.manager("show-environment"))

        self.wsf("enable")
        expected = manager_config / "environment.d" / self.env_file.name
        self.assertEqual(self.status()["env_file"], str(expected))
        self.assertTrue(self.status()["preload_available"])
        self.assertIn(f"LD_PRELOAD=$'{library}'", self.manager("show-environment"))
        self.assertFalse(self.env_file.exists())
        self.wsf("disable")
        self.assertFalse(expected.exists())

    def test_undecodable_manager_words_leave_both_locations_intact(self):
        self.env["MOCK_DOLLAR_QUOTES"] = "1"
        manager_config = self.home / r"config\uncertain"
        external = manager_config / "environment.d" / self.env_file.name
        original = "OTHER=keep\n"
        self.write(external, original)
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}")
        for command in ("enable", "disable"):
            result = self.wsf(command, ok=False)
            self.assertIn("Cannot decode XDG_CONFIG_HOME", result.stderr)
            self.assertEqual(external.read_text(), original)
            self.assertFalse(self.env_file.parent.parent.exists())

        self.manager("unset-environment", "XDG_CONFIG_HOME")
        self.manager("set-environment", r"LD_PRELOAD=/old\folder/libwsf_preload.so")
        result = self.wsf("enable", ok=False)
        self.assertIn("Cannot decode LD_PRELOAD", result.stderr)
        self.assertFalse(self.env_file.parent.parent.exists())

    def test_import_only_xdg_root_does_not_get_a_synthetic_activation(self):
        manager_config = self.home / "config[1]"
        manager_config.mkdir()
        self.env.update(MOCK_DOLLAR_QUOTES="1", MOCK_GENERATOR_STARTUP_HOME="1")
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}/", "LD_PRELOAD=libm.so.6")
        result = self.wsf("enable", ok=False)
        expected = manager_config / "environment.d" / self.env_file.name
        self.assertIn(str(expected), result.stderr)
        self.assertIn("startup XDG_CONFIG_HOME", result.stderr)
        self.assertTrue(expected.is_file())
        self.assertFalse(self.env_file.exists())
        self.assertFalse(self.status()["preload_available"])
        self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")

    def test_custom_xdg_reactivation_reveals_the_generated_preload(self):
        manager_config = self.home / "config[1]"
        env_file = manager_config / "environment.d" / self.env_file.name
        self.env["MOCK_DOLLAR_QUOTES"] = "1"
        self.write(env_file, "LD_PRELOAD=libm.so.6\n")
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}/", "TEST_NAME=keep_me")
        self.wsf("enable")
        expected = f"{LIBRARY}:libm.so.6"
        self.manager("set-environment", f"LD_PRELOAD={expected}")

        self.wsf("disable")
        self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")
        self.wsf("enable")
        self.assertTrue(self.status()["preload_available"])
        self.assertEqual(self.status()["user_manager_ld_preload"], expected)
        self.assertEqual(env_file.read_text(), f"LD_PRELOAD={expected}\n")
        self.assertNotIn("LD_PRELOAD", json.loads((self.home / "manager.json").read_text())["imported"])

        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        self.assertFalse(self.status()["preload_available"])
        self.wsf("repair")
        self.assertEqual(self.status()["user_manager_ld_preload"], expected)
        state = json.loads((self.home / "manager.json").read_text())
        self.assertEqual(state["generated"]["LD_PRELOAD"], expected)
        self.assertNotIn("LD_PRELOAD", state["imported"])
        self.assertEqual(state["imported"]["TEST_NAME"], "keep_me")

    def test_unmatched_custom_xdg_generator_restores_the_imported_preload(self):
        manager_config = self.home / "config[1]"
        env_file = manager_config / "environment.d" / self.env_file.name
        self.env.update(MOCK_DOLLAR_QUOTES="1", MOCK_GENERATOR_STARTUP_HOME="1")
        self.write(env_file, "LD_PRELOAD=libm.so.6:libz.so.1\n")
        original = "libm.so.6 libz.so.1"
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}/",
                     f"LD_PRELOAD={original}", "TEST_NAME=keep_me")

        for command in ("enable", "repair"):
            result = self.wsf(command, ok=False)
            self.assertIn("The previous value is preserved", result.stderr)
            self.assertIn("startup XDG_CONFIG_HOME and any imported LD_PRELOAD override", result.stderr)
            self.assertFalse(self.status()["preload_available"])
            self.assertEqual(self.status()["user_manager_ld_preload"], original)
            state = json.loads((self.home / "manager.json").read_text())
            self.assertNotIn("LD_PRELOAD", state["generated"])
            self.assertEqual(state["imported"]["LD_PRELOAD"], original)
            self.assertEqual(state["imported"]["TEST_NAME"], "keep_me")
        self.assertEqual(env_file.read_text(), f"LD_PRELOAD={LIBRARY}:libm.so.6:libz.so.1\n")

    def test_literal_xdg_directory_detects_external_assignments_before_manager_reload(self):
        library = self.stage_user_installation()
        manager_config = self.home / "config[1]"
        own = manager_config / "environment.d" / self.env_file.name
        external = own.with_name("40-other.conf")
        text = "LD_PRELOAD=libm.so.6\nOTHER=keep\n"
        self.write(external, text)
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}")
        self.assertIsNone(self.status()["user_manager_ld_preload"])
        result = self.wsf("enable", ok=False)
        self.assertIn(str(external), result.stderr)
        self.assertFalse(own.exists())
        self.assertEqual(external.read_text(), text)

        text = f"LD_PRELOAD={library}\nOTHER=keep\n"
        self.write(external, text)
        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        result = self.run_command([UNINSTALL], ok=False)
        self.assertIn(str(external), result.stderr)
        self.assertTrue(library.is_file())
        self.assertEqual(external.read_text(), text)
        self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")

    def test_trailing_slash_in_xdg_root_does_not_conflict_with_own_file(self):
        library = self.stage_user_installation()
        self.manager("set-environment", f"XDG_CONFIG_HOME={self.home}/.config///")
        self.wsf("enable", WSF_LIB_PATH=str(library))
        self.assertEqual(self.status()["env_file"], str(self.env_file))
        self.wsf("disable")
        self.assertFalse(self.env_file.exists())

        self.wsf("enable", WSF_LIB_PATH=str(library))
        self.run_command([UNINSTALL])
        self.assertFalse(self.env_file.exists())
        self.assertFalse(library.exists())

    def test_external_link_with_same_basename_is_distinct_from_own_file(self):
        manager_config = self.home / "custom"
        own = manager_config / "environment.d" / self.env_file.name
        original = f"LD_PRELOAD={LIBRARY}\n"
        self.write(own, original)
        self.env_file.parent.mkdir(parents=True)
        self.env_file.symlink_to(own)
        self.manager("set-environment", f"XDG_CONFIG_HOME={manager_config}/")

        result = self.wsf("disable", ok=False)
        self.assertIn(str(self.env_file), result.stderr)
        self.assertTrue(self.env_file.is_symlink())
        self.assertEqual(own.read_bytes(), original.encode())

    def test_external_link_in_same_directory_and_ambiguous_source_are_named(self):
        original = f"LD_PRELOAD={LIBRARY}\n"
        self.write(self.env_file, original)
        external = self.env_file.with_name("40-linked.conf")
        external.symlink_to(self.env_file)
        result = self.wsf("disable", ok=False)
        self.assertIn(str(external), result.stderr)
        self.assertEqual(self.env_file.read_bytes(), original.encode())

        external.unlink()
        ambiguous = "MY_PATH=first:\\\nsecond\n"
        self.write(external, ambiguous)
        result = self.wsf("disable", ok=False)
        self.assertIn(str(external), result.stderr)
        self.assertEqual(external.read_bytes(), ambiguous.encode())
        self.assertEqual(self.env_file.read_bytes(), original.encode())

    def test_factor_edits_preserve_comments_unknown_keys_and_explicit_axes(self):
        self.write(
            self.config,
            " # saved\nscroll_vertical_factor = 0.4 # keep\n"
            "scroll_horizontal_factor=0.8\nfuture_setting = retained\npinch_zoom_factor=2.2",
        )
        self.wsf("set", "0.1")
        factors = self.get_factors()
        self.assertEqual(factors["scroll_vertical_factor"], 0.1)
        self.assertEqual(factors["scroll_horizontal_factor"], 0.1)
        self.wsf("set", "--scroll-horizontal", "0.23", "--factor", "3.0")
        saved = self.get_factors()
        self.assertEqual(saved["scroll_vertical_factor"], 3.0)
        self.assertEqual(saved["scroll_horizontal_factor"], 0.23)
        self.assertEqual(saved["pinch_zoom_factor"], 2.2)
        text = self.config.read_text()
        self.assertIn(" # saved\nscroll_vertical_factor = 3.0000 # keep\n", text)
        self.assertIn("future_setting = retained\n", text)
        self.assertEqual(self.get_factors(WSF_FACTOR="1.2")["scroll_vertical_factor"], 1.2)
        state = self.status(WSF_SCROLL_VERTICAL_FACTOR="1.9")
        self.assertEqual(state["saved_factors"]["scroll_vertical_factor"], 3.0)
        self.assertEqual(state["factors"]["scroll_vertical_factor"], 1.9)
        for invalid in ("nan", "inf", "0", "5.01", "1.5 # comment"):
            self.wsf("set", "--factor", invalid, ok=False)
        self.assertEqual(self.config.read_text(), text)

    def test_config_unsafe_paths_and_read_errors(self):
        target = self.home / "managed"
        self.write(target, "pinch_zoom_factor=2\n")
        self.config.parent.mkdir(parents=True)
        self.config.symlink_to(target)
        self.wsf("set", "0.35", ok=False)
        self.assertTrue(self.config.is_symlink())
        self.assertEqual(target.read_text(), "pinch_zoom_factor=2\n")
        self.config.unlink()
        self.config.mkdir()
        self.wsf("get", "--json", ok=False)
        self.wsf("set", "0.35", ok=False)
        state = self.status(WSF_SCROLL_VERTICAL_FACTOR="1.7")
        self.assertEqual(state["config_status"], "error")
        self.assertEqual(state["factors"]["scroll_vertical_factor"], 1.7)
        self.config.rmdir()
        lock = self.config.with_suffix(".lock")
        lock.unlink()
        lock.symlink_to(target)
        self.wsf("set", "0.35", ok=False)
        self.assertFalse(self.config.exists())
        self.assertEqual(target.read_text(), "pinch_zoom_factor=2\n")

        lock.unlink()
        self.config.hardlink_to(target)
        self.wsf("set", "0.35", ok=False)
        self.assertEqual(self.config.stat().st_ino, target.stat().st_ino)
        self.config.unlink()
        if os.getuid() != 0:
            previous = "pinch_zoom_factor=2\nfuture_key=keep me\n"
            self.config.write_text(previous)
            self.config.chmod(0)
            try:
                self.wsf("get", "--json", ok=False)
                self.wsf("set", "0.35", ok=False)
            finally:
                self.config.chmod(0o600)
            self.assertEqual(self.config.read_text(), previous)

    def test_concurrent_updates(self):
        changes = (
            ("--scroll-vertical", 0.4), ("--scroll-horizontal", 0.8),
            ("--pinch-zoom", 1.5), ("--pinch-rotate", 1.7),
        )
        for _ in range(5):
            if self.config.exists():
                self.config.unlink()
            with ThreadPoolExecutor(max_workers=4) as pool:
                results = [pool.submit(self.wsf, "set", option, str(value))
                           for option, value in changes]
                for result in results:
                    result.result()
            factors = self.get_factors()
            for option, value in changes:
                self.assertEqual(factors[f"{option[2:].replace('-', '_')}_factor"], value)

    def test_user_uninstall_finds_layouts_and_keeps_other_install(self):
        if os.getuid() == 0:
            self.skipTest("the user uninstall command requires an unprivileged user")
        prefix = self.home / ".local"
        paths = [
            prefix / layout / "wayland-scroll-factor" / LIBRARY.name
            for layout in ("lib", "lib64", "lib/mock-linux-gnu")
        ]
        for library in paths:
            library.parent.mkdir(parents=True)
            shutil.copyfile(LIBRARY, library)
        cli = prefix / "bin/wsf"
        cli.parent.mkdir()
        shutil.copy2(CLI, cli)
        self.wsf("set", "0.41")
        self.wsf("enable", WSF_LIB_PATH=str(paths[-1]))
        self.run_command([UNINSTALL], ok=False, MOCK_RELOAD_FAIL="1")
        self.assertTrue(all(path.is_file() for path in paths))
        self.manager("set-environment", f"LD_PRELOAD={paths[-1]}:libm.so.6")
        self.run_command([UNINSTALL], LIBDIR="lib64")
        self.assertTrue(all(not path.exists() for path in paths))
        self.assertFalse(cli.exists())
        self.assertEqual(list(prefix.rglob(".wsf-remove-*")), [])
        value = self.status()["user_manager_ld_preload"]
        self.assertEqual(value, "libm.so.6")
        self.assertEqual(self.run_command(["/usr/bin/true"], LD_PRELOAD=value).stderr, "")
        self.assertEqual(self.get_factors()["scroll_vertical_factor"], 0.41)

        cli.parent.mkdir(exist_ok=True)
        shutil.copy2(CLI, cli)
        shutil.copyfile(LIBRARY, paths[0])
        self.write(self.env_file, f"LD_PRELOAD={LIBRARY}:libm.so.6\n")
        self.manager("unset-environment", "LD_PRELOAD")
        self.run_command([UNINSTALL])
        self.assertFalse(paths[0].exists())
        self.assertTrue(LIBRARY.exists())
        self.assertEqual(self.env_file.read_text(), f"LD_PRELOAD={LIBRARY}:libm.so.6\n")

    def test_uninstall_refuses_a_library_link_into_another_installation(self):
        if os.getuid() == 0:
            self.skipTest("the user uninstall command requires an unprivileged user")
        local = self.home / ".local/lib/wayland-scroll-factor" / LIBRARY.name
        local.parent.mkdir(parents=True)
        local.symlink_to(LIBRARY)
        self.wsf("enable")
        self.run_command([UNINSTALL], ok=False)
        self.assertTrue(local.is_symlink())
        self.assertTrue(self.status()["preload_available"])
        self.assertTrue(LIBRARY.is_file())

    def stage_user_installation(self, *, cli=True, library=True):
        if os.getuid() == 0:
            self.skipTest("the user uninstall command requires an unprivileged user")
        prefix = self.home / ".local"
        local = prefix / "lib/wayland-scroll-factor" / LIBRARY.name
        local.parent.mkdir(parents=True)
        if library:
            shutil.copyfile(LIBRARY, local)
        if cli:
            (prefix / "bin").mkdir()
            shutil.copy2(CLI, prefix / "bin/wsf")
        return local

    def test_no_helper_leaves_even_an_aliased_or_hidden_reference_untouched(self):
        library = self.stage_user_installation(cli=False)
        alias = self.home / "alias.so"
        alias.symlink_to(library)
        inputs = (
            f"LD_PRELOAD={alias}\nOTHER=1\n",
            f"LD_PRELOAD=libm.so.6:\\\n{library}\n",
            f"# Generated by wsf\nLD_PRELOAD={library}\n",
            "OTHER=1\n",
        )
        self.assertIsNone(shutil.which("wsf", path=self.env["PATH"]))
        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        for text in inputs:
            with self.subTest(text=text):
                self.write(self.env_file, text)
                result = self.run_command([UNINSTALL], ok=False)
                self.assertIn("No compatible WSF removal helper", result.stderr)
                self.assertIn("released 1.0.4", result.stderr)
                self.assertTrue(library.is_file())
                self.assertEqual(self.env_file.read_text(), text)
                self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")

    def test_separate_cli_on_path_can_remove_only_the_target_installation(self):
        local = self.stage_user_installation(cli=False)
        second = self.home / "another"
        helper = second / "bin/wsf"
        helper.parent.mkdir(parents=True)
        other_library = second / LIBRARY.name
        shutil.copy2(CLI, helper)
        shutil.copy2(LIBRARY, other_library)
        self.env["PATH"] = f"{helper.parent}:{self.env['PATH']}"
        alias = self.home / "retiring-alias.so"
        alias.symlink_to(local)
        value = f"{local}:{alias}:{other_library}:libm.so.6"
        self.write(self.env_file, f"LD_PRELOAD={value}\nOTHER=1\n")
        self.manager("set-environment", f"LD_PRELOAD={value}")
        self.run_command([UNINSTALL])
        self.assertFalse(local.exists())
        self.assertTrue(helper.is_file())
        self.assertTrue(other_library.is_file())
        self.assertEqual(self.env_file.read_text(), f"LD_PRELOAD={other_library}:libm.so.6\nOTHER=1\n")
        self.assertEqual(self.status()["user_manager_ld_preload"], f"{other_library}:libm.so.6")

    def test_uninstall_refuses_a_continued_reference_in_an_external_file(self):
        library = self.stage_user_installation()
        external = self.env_file.with_name("99-external.conf")
        text = f"LD_PRELOAD=libm.so.6:\\\n{library}\nKEEP=1\n"
        self.write(external, text)
        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        failed = self.run_command([UNINSTALL], ok=False)
        self.assertIn("competing LD_PRELOAD", failed.stderr)
        self.assertTrue(library.is_file())
        self.assertEqual(external.read_bytes(), text.encode())

    def test_old_path_cli_is_only_probed_and_linked_configs_are_preserved(self):
        local = self.stage_user_installation(cli=False)
        old_cli = self.home / "old/bin/wsf"
        self.write(old_cli, '#!/bin/sh\ntest "$#" -eq 0 || exit 99\nexit 1\n')
        old_cli.chmod(0o700)
        helper = self.home / "new/bin/wsf"
        helper.parent.mkdir(parents=True)
        shutil.copy2(CLI, helper)
        self.env["PATH"] = f"{old_cli.parent}:{helper.parent}:{self.env['PATH']}"
        target = self.home / "managed.conf"
        text = f"# Generated by wsf\nLD_PRELOAD={local}\n"
        self.write(target, text)
        self.env_file.parent.mkdir(parents=True)
        self.env_file.symlink_to(target)
        failed = self.run_command([UNINSTALL], ok=False)
        self.assertIn("Cannot safely edit", failed.stderr)
        self.assertEqual(target.read_bytes(), text.encode())
        self.assertTrue(self.env_file.is_symlink())
        self.assertTrue(local.is_file())

        self.env_file.unlink()
        self.write(self.env_file, text)
        self.run_command([UNINSTALL])
        self.assertFalse(local.exists())
        self.assertTrue(old_cli.exists())
        self.assertTrue(helper.exists())

    def test_updated_build_archives_exact_legacy_file_with_missing_library(self):
        local = self.stage_user_installation(cli=False, library=False)
        helper = Path(self.env["BUILD_DIR"]) / "tools/wsf"
        helper.parent.mkdir(parents=True)
        shutil.copy2(CLI, helper)
        text = f"# Generated by wsf\nLD_PRELOAD={local}\n"
        self.write(self.env_file, text)
        self.manager("set-environment", f"LD_PRELOAD={local}", "UNRELATED=keep")
        self.run_command([UNINSTALL])
        self.assertFalse(self.env_file.exists())
        backups = list(self.env_file.parent.glob(f"{self.env_file.name}.disabled.*"))
        self.assertEqual(len(backups), 1)
        self.assertEqual(backups[0].read_bytes(), text.encode())
        self.assertIsNone(self.status()["user_manager_ld_preload"])
        self.assertIn("UNRELATED=keep", self.manager("show-environment"))

    def test_uninstall_clears_dead_triplets_and_prefixes_but_keeps_live_other(self):
        local = self.stage_user_installation()
        former_triplet = self.home / ".local/lib/former-machine/wayland-scroll-factor" / local.name
        former_prefix = self.home / "old-prefix/lib/wayland-scroll-factor" / local.name
        not_directory = self.home / ".local/lib/previous"
        not_directory.write_text("unrelated file")
        old_nested = not_directory / "wayland-scroll-factor" / local.name
        foreign = self.home / "live" / local.name
        foreign.parent.mkdir()
        shutil.copyfile(LIBRARY, foreign)
        value = f"{former_triplet}:{old_nested}:{local}:{former_prefix}:{foreign}:libm.so.6"
        self.write(self.env_file, f"LD_PRELOAD={value}\nOTHER=1\n")
        self.manager("set-environment", f"LD_PRELOAD={value}", "UNRELATED=keep")
        self.run_command([UNINSTALL])
        expected = f"{foreign}:libm.so.6"
        self.assertEqual(self.env_file.read_text(), f"LD_PRELOAD={expected}\nOTHER=1\n")
        self.assertEqual(self.status()["user_manager_ld_preload"], expected)
        self.assertFalse(local.exists())
        self.assertTrue(foreign.is_file())
        self.assertEqual(not_directory.read_text(), "unrelated file")
        self.assertIn("UNRELATED=keep", self.manager("show-environment"))

    def test_before_uninstall_clears_a_missing_entry_and_refuses_unverified_paths(self):
        local = self.stage_user_installation()
        old = self.home / ".local/lib/previous/wayland-scroll-factor" / local.name
        self.write(self.env_file, f"LD_PRELOAD={old}\n")
        self.manager("set-environment", f"LD_PRELOAD={old}")
        self.wsf("disable", "--before-uninstall", local)
        self.assertFalse(self.env_file.exists())
        self.assertIsNone(self.status()["user_manager_ld_preload"])
        self.assertTrue(local.exists())

        loop = self.home / local.name
        loop.symlink_to(loop)
        content = f"LD_PRELOAD={loop}:{local}\nOTHER=1\n"
        self.write(self.env_file, content)
        result = self.run_command([UNINSTALL], ok=False)
        self.assertIn("Cannot verify preload path", result.stderr)
        self.assertEqual(self.env_file.read_text(), content)
        self.assertTrue(local.exists())

    def test_uninstall_clears_dangling_wsf_alias_from_file_and_import(self):
        library = self.stage_user_installation()
        alias = self.home / "alias.so"
        alias.symlink_to(library.relative_to(self.home))
        original = f"LD_PRELOAD={alias}:libm.so.6\nOTHER=keep\n"
        self.write(self.env_file, original)
        self.wsf("repair", WSF_LIB_PATH=str(library))
        self.assertEqual(self.env_file.read_text(), original)

        library.rename(self.home / "retained-library.so")
        self.manager("set-environment", f"LD_PRELOAD=libm.so.6:{alias}", "UNRELATED=keep")
        self.run_command([UNINSTALL])
        self.assertEqual(self.env_file.read_text(), "LD_PRELOAD=libm.so.6\nOTHER=keep\n")
        self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")
        self.assertIn("UNRELATED=keep", self.manager("show-environment"))
        self.assertTrue(alias.is_symlink())
        self.assertTrue((self.home / "retained-library.so").is_file())
        self.assertFalse((self.home / ".local/bin/wsf").exists())

    def test_unverified_dangling_alias_in_import_leaves_files_untouched(self):
        library = self.stage_user_installation()
        alias = self.home / "unknown-alias.so"
        alias.symlink_to(self.home / "missing-alias-target.so")
        original = f"LD_PRELOAD={library}:libm.so.6\nOTHER=keep\n"
        self.write(self.env_file, original)
        self.manager("set-environment", f"LD_PRELOAD={alias}:libm.so.6")
        result = self.run_command([UNINSTALL], ok=False)
        self.assertIn(str(alias), result.stderr)
        self.assertEqual(self.env_file.read_bytes(), original.encode())
        self.assertTrue(alias.is_symlink())
        self.assertTrue(library.is_file())
        self.assertTrue((self.home / ".local/bin/wsf").is_file())
        self.assertEqual(self.status()["user_manager_ld_preload"], f"{alias}:libm.so.6")

    @contextmanager
    def removal_during_reload(self, *, success):
        with subprocess.Popen(
            [UNINSTALL], env=self.env | {"MOCK_RELOAD_BARRIER": "1"},
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        ) as removing:
            try:
                deadline = time.monotonic() + 5
                while not (self.home / "reload-ready").exists():
                    self.assertIsNone(removing.poll())
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                yield
            finally:
                (self.home / "reload-continue").touch()
                output = removing.communicate(timeout=10)
            self.assertEqual(removing.returncode, 0 if success else 1, output)
            if not success:
                self.assertIn("Cannot safely remove", output[1])

    def test_removal_preserves_a_replaced_library(self):
        library = self.stage_user_installation()
        self.wsf("enable", WSF_LIB_PATH=str(library))
        with self.removal_during_reload(success=False):
            replacement = library.with_suffix(".new")
            replacement.write_bytes(b"new installation")
            replacement.replace(library)
        self.assertEqual(library.read_bytes(), b"new installation")
        self.assertTrue((self.home / ".local/bin/wsf").is_file())

    def test_removal_preserves_a_replaced_parent_and_the_original(self):
        library = self.stage_user_installation()
        original_dir = library.parent.with_name("previous")
        with self.removal_during_reload(success=False):
            library.parent.rename(original_dir)
            self.write(library, "another installation")
        self.assertEqual(library.read_text(), "another installation")
        self.assertEqual((original_dir / library.name).read_bytes(), LIBRARY.read_bytes())

    def test_removal_rechecks_the_whole_installation_before_deleting(self):
        library = self.stage_user_installation()
        new_gui = self.home / ".local/bin/wsf-gui"
        with self.removal_during_reload(success=False):
            new_gui.write_text("new launcher")
        self.assertEqual(new_gui.read_text(), "new launcher")
        self.assertTrue(library.is_file())

    def test_removal_rechecks_the_parent_of_a_missing_library(self):
        library = self.stage_user_installation(library=False)
        with self.removal_during_reload(success=False):
            library.parent.rename(library.parent.with_name("previous"))
            library.parent.mkdir()
        self.assertTrue((self.home / ".local/bin/wsf").is_file())

    def test_removal_keeps_lock_through_unlink_and_queued_commands_recheck_library(self):
        library = self.stage_user_installation()
        self.wsf("enable", WSF_LIB_PATH=str(library))
        waiter_env = self.env | {"WSF_LIB_PATH": str(library)}
        with ExitStack() as stack:
            with self.removal_during_reload(success=True):
                self.assertTrue(library.exists())
                waiters = [stack.enter_context(subprocess.Popen(
                    [CLI, cmd], env=waiter_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                )) for cmd in ("enable", "repair")]
                time.sleep(0.10)
                for command in waiters:
                    self.assertIsNone(command.poll())
            for command in waiters:
                output = command.communicate(timeout=10)
                self.assertEqual(command.returncode, 1, output)
                self.assertIn("Library not found", output[1])
        self.assertFalse(library.exists())
        self.assertFalse(self.env_file.exists())
        self.assertIsNone(self.status()["user_manager_ld_preload"])

    def test_external_assignments_block_changes_even_before_manager_sees_them(self):
        external = self.env_file.with_name("40-external.conf")
        preset = "LD_PRELOAD=libm.so.6\nKEEP=1\n"
        self.write(external, preset)
        self.assertIsNone(self.status()["user_manager_ld_preload"])
        self.wsf("enable", ok=False)
        self.assertFalse(self.env_file.exists())
        self.assertEqual(external.read_text(), preset)
        self.manager("set-environment", "LD_PRELOAD=")
        self.wsf("repair", ok=False)
        self.assertFalse(self.env_file.exists())

        preset = f"LD_PRELOAD={LIBRARY}\nKEEP=1\n"
        self.write(external, preset)
        self.manager("set-environment", "LD_PRELOAD=libm.so.6")
        self.wsf("disable", ok=False)
        self.assertEqual(external.read_text(), preset)
        self.assertEqual(self.status()["user_manager_ld_preload"], "libm.so.6")

    def test_repair_reconciles_missing_foreign_entries_in_imported_value(self):
        for suffix in ("", ":libz.so.1"):
            with self.subTest(suffix=suffix):
                old = self.home / "missing" / LIBRARY.name
                self.write(self.env_file, f"LD_PRELOAD={old}:libm.so.6\n")
                self.manager("set-environment", f"LD_PRELOAD={LIBRARY}{suffix}", "UNRELATED=keep")
                self.wsf("repair")
                self.assertEqual(self.env_file.read_text(), f"LD_PRELOAD={LIBRARY}:libm.so.6\n")
                self.assertEqual(self.status()["user_manager_ld_preload"], f"{LIBRARY}{suffix}:libm.so.6")
                self.assertIn("UNRELATED=keep", self.manager("show-environment"))

    def test_environment_parser_preserves_crlf_and_refuses_ambiguous_line_boundaries(self):
        for text in (
            f"""OTHER="hello" 'a\nLD_PRELOAD={LIBRARY}\nb'\n""",
            f"LD_PRELOAD={LIBRARY}\rDATA=must_stay\r",
            f"# Comment continues \\\nLD_PRELOAD={LIBRARY}\nOTHER=1\n",
        ):
            with self.subTest(text=text):
                self.write(self.env_file, text)
                self.wsf("disable", ok=False)
                self.assertEqual(self.env_file.read_bytes(), text.encode())
        self.write(self.env_file, f"# keep\r\nLD_PRELOAD={LIBRARY}:libm.so.6\r\nDATA=must_stay\r\n")
        self.wsf("disable")
        self.assertEqual(self.env_file.read_bytes(), b"# keep\r\nLD_PRELOAD=libm.so.6\r\nDATA=must_stay\r\n")

    def test_interposer_scaling_and_session_observations(self):
        self.wsf("set", "--scroll-vertical", "0.35", "--scroll-horizontal", "0.75",
                 "--pinch-zoom", "5", "--pinch-rotate", "0.5")
        with self.reader(WSF_PINCH_ROTATE_FACTOR="0.4") as input_sample:
            values = input_sample(0.7)
            self.assertEqual(values[:5], [3.5, 7.5, 120, 1, 3.5])
            self.assertTrue(math.isclose(values[5], 0.7 / 2.2, rel_tol=1e-5))
            self.assertEqual(values[6:], [4.8, 3.5])
            self.assertEqual(input_sample(1.0)[5], 1)
            self.assertEqual(input_sample(1.2)[5], 2)
            self.assertEqual(input_sample(0.0)[5], 0)
            self.assertGreater(input_sample("4.9406564584124654e-324")[5], 0)
            self.assertTrue(math.isnan(input_sample("nan")[5]))
            state = self.status()
            self.assertTrue(state["gnome_shell_same_session"])
            self.assertTrue(state["gnome_shell_library_mapped"])
            self.assertEqual(state["gnome_shell_factor_overrides"], 8)
            self.assertFalse(self.status(XDG_SESSION_ID="other-session")["gnome_shell_same_session"])

    def test_config_changes_reach_a_running_preload(self):
        self.wsf("set", "--scroll-vertical", "0.5", "--scroll-horizontal", "0.75")
        with self.reader(WSF_PINCH_ROTATE_FACTOR="0.4") as input_sample:
            def vertical():
                return input_sample(1.0)[0]

            with self.subTest("config read at startup"):
                self.assertEqual(input_sample(0.6), [5, 7.5, 120, 1, 5, 0.6, 4.8, 5])

            with self.subTest("wsf set during a gesture, through inotify"):
                with self.hidden_from_stat():
                    self.wsf("set", "--scroll-vertical", "0.7", "--pinch-zoom", "0.5")
                self.assertEqual(input_sample(0.6), [7, 7.5, 120, 1, 7, 0.8, 4.8, 7])

            with self.subTest("two wsf set in a row, through inotify"):
                with self.hidden_from_stat():
                    self.wsf("set", "--scroll-vertical", "2")
                    self.wsf("set", "--scroll-vertical", "3")
                self.assertEqual(vertical(), 30)

            with self.subTest("in-place edit, through inotify"):
                with self.hidden_from_stat():
                    self.write(self.config, "scroll_vertical_factor=0.25\n")
                self.assertEqual(vertical(), 2.5)

            with self.subTest("other files in the directory do not cause a reload"):
                before = vertical(), self.reload_count()
                staging = self.config.with_name("config.tmp.test")
                self.write(staging, "scroll_vertical_factor=5\n")
                staging.unlink()
                self.write(self.config.with_name("config.lock"), "")
                self.assertEqual((vertical(), self.reload_count()), before)

            with self.subTest("config removed, through inotify"):
                # stat() sees a missing file whatever its mtime, so rely on time:
                # after a pause the first sample restarts the 250 ms interval.
                # Only an attempt that ends within it can prove anything.
                for _ in range(5):
                    self.write(self.config, "scroll_vertical_factor=0.25\n")
                    time.sleep(0.26)
                    started = time.monotonic()
                    self.assertEqual(vertical(), 2.5)
                    self.config.unlink()
                    value = vertical()
                    if time.monotonic() - started < 0.24:
                        self.assertEqual(value, 10)
                        break
                else:
                    time.sleep(0.26)
                    self.assertEqual(vertical(), 10)
                    self.skipTest("too slow to tell inotify from the stat() fallback")

            with self.subTest("directory removed and recreated, through stat()"):
                shutil.rmtree(self.config.parent)
                vertical()  # Drops the watch: inotify cannot see the new directory.
                self.wsf("set", "--scroll-vertical", "4")
                time.sleep(0.26)
                self.assertEqual(vertical(), 40)

            with self.subTest("wsf set after the watch is armed again, through inotify"):
                with self.hidden_from_stat():
                    self.wsf("set", "--scroll-vertical", "1.5")
                self.assertEqual(vertical(), 15)

    def test_trace_reports_axis_source_without_libinput_client_bugs(self):
        self.wsf("set", "--scroll-vertical", "0.35")
        result = subprocess.run(
            [READER], input="1.0\n", text=True, capture_output=True, timeout=5,
            env=self.env | {"LD_PRELOAD": str(LIBRARY), "WSF_TRACE": "1"}, check=True,
        )
        self.assertNotIn("client bug", result.stderr)
        for hook, scaled, event_type, source in (
            ("scroll_value", "yes", 405, 2), ("scroll_value", "yes", 406, 3),
            ("scroll_value_v120", "no", 404, 1), ("axis_value", "yes", 403, 2),
        ):
            self.assertRegex(
                result.stderr,
                rf"trace {hook}: .* scaled={scaled} .* event_type={event_type} axis_source={source}\n",
            )

    def test_interposer_keeps_environment_override_when_config_cannot_be_read(self):
        self.config.mkdir(parents=True)
        result = subprocess.run(
            [READER], input="1.0\n", text=True, capture_output=True, timeout=5,
            env=self.env | {"LD_PRELOAD": str(LIBRARY), "WSF_SCROLL_VERTICAL_FACTOR": "1.7"},
            check=True,
        )
        self.assertEqual(list(map(float, result.stdout.splitlines()[1].split()))[:5],
                         [17, 10, 120, 1, 17])

    def test_gnome_launchers_pass_preload_and_ordinary_scripts_prune(self):
        preload = f"{LIBRARY}:libm.so.6"
        for name in ("gnome-session", "gnome-session-binary", "ordinary-script"):
            script = self.home / name
            script.write_text("#!/bin/sh\nprintf '%s\\n' \"$LD_PRELOAD\"\n")
            script.chmod(0o700)
            result = self.run_command([script], LD_PRELOAD=preload)
            self.assertEqual(result.stdout.strip(), "libm.so.6" if name == "ordinary-script" else preload)

        wrapper = self.home / "gnome-session"
        wrapper.write_text("#!/bin/sh\nexec \"$1\"\n")
        result = subprocess.run(
            [wrapper, READER], input="1.0\n", env=self.env | {"LD_PRELOAD": preload},
            text=True, capture_output=True, timeout=5, check=True,
        )
        self.assertEqual(result.stdout.splitlines()[0], "libm.so.6")

    @unittest.skipUnless(HYPRLAND, "only the opt-in build has Hyprland support")
    def test_hyprland_apply_with_only_pinch_keeps_native_scroll(self):
        state = self.home / "hypr-factor"
        state.write_text("0.45")
        self.env.update(WSF_TEST_HYPRLAND="1", XDG_CURRENT_DESKTOP="Hyprland")
        self.wsf("set", "--pinch-zoom", "0.8")
        self.wsf("apply")
        self.assertEqual(float(state.read_text()), 0.45)
        self.wsf("apply", WSF_SCROLL_VERTICAL_FACTOR="0.35")
        self.assertEqual(float(state.read_text()), 0.35)

    @unittest.skipUnless(HYPRLAND, "only the opt-in build has Hyprland support")
    def test_hyprland_uses_effective_vertical_and_reports_failure(self):
        state = self.home / "hypr-factor"
        state.write_text("1")
        self.env.update(WSF_TEST_HYPRLAND="1", XDG_CURRENT_DESKTOP="Hyprland")
        self.wsf("set", "--scroll-vertical", "0.25", "--scroll-horizontal", "0.7")
        self.assertEqual(float(state.read_text()), 0.25)
        self.wsf("apply")
        self.assertEqual(float(state.read_text()), 0.25)
        self.wsf("set", "3.0", WSF_SCROLL_VERTICAL_FACTOR="1.4")
        self.assertEqual(float(state.read_text()), 1.4)
        result = self.wsf("set", "--scroll-vertical", "0.9", MOCK_HYPR_FAIL="1", ok=False)
        self.assertIn("Factors were saved", result.stderr)
        self.assertEqual(self.get_factors()["scroll_vertical_factor"], 0.9)
        self.assertEqual(float(state.read_text()), 1.4)


if __name__ == "__main__":
    unittest.main(verbosity=2)
