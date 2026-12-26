#!/usr/bin/env python3

import json
import os
import shutil
import subprocess

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")

from gi.repository import Adw, Gio, GLib, Gtk

APP_ID = "io.github.danielgrasso.WaylandScrollFactor"
FACTOR_MIN = 0.05
FACTOR_MAX = 5.0
DEFAULT_FACTOR = 1.0
DEBOUNCE_MS = 350
APPLY_TOAST_THROTTLE_MS = 1200
STATUS_TOAST_THROTTLE_MS = 3000

CLI_MAP = {
    "scroll_vertical": "--scroll-vertical",
    "scroll_horizontal": "--scroll-horizontal",
    "pinch_zoom": "--pinch-zoom",
    "pinch_rotate": "--pinch-rotate",
}

# Stock symbolic icons only (shipped by adwaita-icon-theme): consistent
# stroke weight, and Adw.ActionRow prefixes align them on one axis for
# free — no hand-tuned label widths.
ROWS = (
    ("scroll_vertical", "Vertical scroll", "object-flip-vertical-symbolic"),
    ("scroll_horizontal", "Horizontal scroll", "object-flip-horizontal-symbolic"),
    ("pinch_zoom", "Pinch zoom", "zoom-in-symbolic"),
    ("pinch_rotate", "Pinch rotate", "object-rotate-right-symbolic"),
)


class WsfWindow(Adw.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app)
        self.set_title("Wayland Scroll Factor")
        self.set_default_size(560, 480)
        # Below ~500px the slider rows have no room left for the title and
        # libadwaita starts wrapping it letter by letter; a realistic floor
        # keeps every row on one line (title-lines=1 guards the rest).
        self.set_size_request(500, -1)

        self._cli_path = self._find_wsf()
        self._version = self._get_version()
        self._debounce_id = 0
        self._pending_factors = {}
        self._sliders = {}
        self._loading = True
        self._status = {}
        self.connect("close-request", self._on_close_request)

        self._toast_overlay = Adw.ToastOverlay()
        self.set_content(self._toast_overlay)
        self._last_apply_toast_at = 0
        self._last_status_toast_at = 0

        header = Adw.HeaderBar()
        window_title = Adw.WindowTitle(title="Wayland Scroll Factor")
        if self._version:
            window_title.set_subtitle(f"v{self._version}")
        header.set_title_widget(window_title)

        menu = Gio.Menu()
        menu.append("About Wayland Scroll Factor", "win.about")
        menu_button = Gtk.MenuButton()
        menu_button.set_icon_name("open-menu-symbolic")
        menu_button.set_menu_model(menu)
        menu_button.set_tooltip_text("Main menu")
        menu_button.set_primary(True)
        header.pack_end(menu_button)

        about_action = Gio.SimpleAction.new("about", None)
        about_action.set_enabled(hasattr(Adw, "AboutDialog") or hasattr(Adw, "AboutWindow"))
        about_action.connect("activate", self._on_about)
        self.add_action(about_action)

        if hasattr(Adw, "ToolbarView"):
            layout = Adw.ToolbarView()
            layout.add_top_bar(header)
            set_page = layout.set_content
        else:
            layout = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
            layout.append(header)
            set_page = layout.append
        self._toast_overlay.set_child(layout)

        if not self._cli_path:
            status = Adw.StatusPage()
            status.set_icon_name("dialog-warning-symbolic")
            status.set_title("wsf Not Found")
            status.set_description(
                "Install the CLI and ensure it is in PATH (e.g. ~/.local/bin)."
            )
            set_page(status)
            self._loading = False
            return

        # Adw.PreferencesPage gives the HIG layout for free: boxed-list
        # groups, content clamp, scrolling.
        page = Adw.PreferencesPage()
        page.set_vexpand(True)
        set_page(page)

        # One shared width for the scale+spin+undo cluster of every row:
        # without this each ActionRow splits its own leftover space and
        # the four sliders end up with four different lengths.
        self._suffix_group = Gtk.SizeGroup(mode=Gtk.SizeGroupMode.HORIZONTAL)
        scroll_group = Adw.PreferencesGroup(title="Scroll Sensitivity")
        scroll_group.set_description("1.00 is the system default speed")
        page.add(scroll_group)
        for key, title, icon_name in ROWS:
            scroll_group.add(self._build_factor_row(key, title, icon_name))

        system_group = Adw.PreferencesGroup(title="System Integration")
        page.add(system_group)
        self._enabled_row = self._build_switch_row(
            "GNOME Preload", "Enable or disable requires logging out and back in"
        )
        system_group.add(self._enabled_row)

        self._loading = False
        self._refresh_all()

    # ── widgets ──────────────────────────────────────────────────────

    def _build_factor_row(self, key, title, icon_name):
        row = Adw.ActionRow(title=title)
        if hasattr(row, "set_title_lines"):
            row.set_title_lines(1)
        row.add_prefix(Gtk.Image.new_from_icon_name(icon_name))

        adjustment = Gtk.Adjustment(
            value=DEFAULT_FACTOR,
            lower=FACTOR_MIN,
            upper=FACTOR_MAX,
            step_increment=0.05,
            page_increment=0.25,
            page_size=0.0,
        )

        scale = Gtk.Scale(orientation=Gtk.Orientation.HORIZONTAL, adjustment=adjustment)
        scale.set_draw_value(False)
        scale.set_valign(Gtk.Align.CENTER)
        scale.set_size_request(200, -1)
        scale.add_mark(DEFAULT_FACTOR, Gtk.PositionType.BOTTOM, None)
        self._set_accessible_name(scale, title)

        spin = Gtk.SpinButton(adjustment=adjustment, climb_rate=0.05, digits=2)
        spin.set_numeric(True)
        spin.set_update_policy(Gtk.SpinButtonUpdatePolicy.IF_VALID)
        spin.set_valign(Gtk.Align.CENTER)
        spin.set_width_chars(4)
        self._set_accessible_name(spin, f"{title} value")

        undo = Gtk.Button.new_from_icon_name("edit-undo-symbolic")
        undo.add_css_class("flat")
        undo.set_valign(Gtk.Align.CENTER)
        undo.set_tooltip_text(f"Reset to {DEFAULT_FACTOR:.2f}")
        undo.connect("clicked", self._on_reset_clicked, key)
        self._set_accessible_name(undo, f"Reset {title}")

        suffix_box = Gtk.Box(orientation=Gtk.Orientation.HORIZONTAL, spacing=8)
        suffix_box.append(scale)
        suffix_box.append(spin)
        suffix_box.append(undo)
        self._suffix_group.add_widget(suffix_box)
        row.add_suffix(suffix_box)
        row.set_activatable(False)

        adjustment.connect("value-changed", self._on_adjustment_changed, key)
        self._sliders[key] = {
            "adjustment": adjustment, "undo": undo, "row": row,
            "spin": spin, "displayed": spin.get_text(),
        }
        spin.connect("value-changed", self._on_spin_value_changed, key)
        self._sync_undo_visibility(key)
        return row

    def _build_switch_row(self, title, subtitle):
        if hasattr(Adw, "SwitchRow"):
            row = Adw.SwitchRow(title=title, subtitle=subtitle)
            row.connect("notify::active", self._on_enabled_toggled)
            self._enable_getter = row.get_active
            self._enable_setter = row.set_active
            self._enable_sensitive = row.set_sensitive
            return row
        # Older libadwaita (< 1.4): plain ActionRow + Switch.
        row = Adw.ActionRow(title=title, subtitle=subtitle)
        switch = Gtk.Switch(valign=Gtk.Align.CENTER)
        row.add_suffix(switch)
        row.set_activatable_widget(switch)
        switch.connect("notify::active", self._on_enabled_toggled)
        self._enable_getter = switch.get_active
        self._enable_setter = switch.set_active
        self._enable_sensitive = switch.set_sensitive
        return row

    def _set_accessible_name(self, widget, name):
        if hasattr(widget, "update_property") and hasattr(Gtk, "AccessibleProperty"):
            try:
                widget.update_property([Gtk.AccessibleProperty.LABEL], [name])
                return
            except Exception:
                pass
        widget.set_tooltip_text(name)

    # ── slider plumbing ──────────────────────────────────────────────

    def _set_slider_value(self, key, value):
        slider = self._sliders.get(key)
        if not slider:
            return
        slider["adjustment"].set_value(value)
        self._sync_undo_visibility(key)

    def _sync_undo_visibility(self, key):
        slider = self._sliders.get(key)
        if not slider:
            return
        at_default = abs(slider["adjustment"].get_value() - DEFAULT_FACTOR) < 1e-6
        slider["undo"].set_opacity(0.0 if at_default else 1.0)
        slider["undo"].set_can_target(not at_default)

    def _on_reset_clicked(self, _button, key):
        self._set_slider_value(key, DEFAULT_FACTOR)

    def _on_adjustment_changed(self, adjustment, key):
        self._sync_undo_visibility(key)
        if self._loading or not self._supports_writes:
            return
        self._schedule_apply(key, adjustment.get_value())

    def _schedule_apply(self, key, value):
        self._pending_factors[key] = value
        if self._debounce_id:
            GLib.source_remove(self._debounce_id)
        self._debounce_id = GLib.timeout_add(DEBOUNCE_MS, self._apply_after_delay)

    def _apply_after_delay(self):
        self._debounce_id = 0
        self._flush_factors()
        return GLib.SOURCE_REMOVE

    def _flush_factors(self):
        if self._debounce_id:
            GLib.source_remove(self._debounce_id)
            self._debounce_id = 0
        if not self._pending_factors:
            return True

        args = ["set"]
        changed = tuple(self._pending_factors)
        for key, value in self._pending_factors.items():
            args.extend((CLI_MAP[key], f"{value:.4f}"))
        self._pending_factors.clear()
        result = self._run_wsf(args)
        self._refresh_all()
        if not result or result.returncode:
            self._show_toast(
                (result.stderr.strip() if result else "") or "Failed to save factors."
            )
            return False

        status = self._status
        confirmed_shell = (
            self._mapped_in_shell and not status.get("gnome_shell_library_deleted")
        )
        action = None
        if confirmed_shell and any(self._factor_overridden(key) for key in changed):
            message = "Saved. The GNOME Shell environment overrides some of these settings."
        elif status.get("preload_available") and not confirmed_shell:
            message = "Saved. Log out and back in to load WSF."
        elif status.get("preload_configured") and not status.get("preload_available"):
            message = "Saved. Check the user manager before logging in again."
        elif self._preload_off:
            message = "Saved, but WSF is off."
            action = ("Turn On", lambda *_args: self._enable_setter(True))
        else:
            message = "Saved."
        self._show_apply_toast(message, action)
        return True

    def _on_spin_value_changed(self, spin, key):
        self._sliders[key]["displayed"] = spin.get_text()

    def _on_close_request(self, *_args):
        if self._supports_writes:
            for slider in self._sliders.values():
                spin = slider["spin"]
                # Updating an untouched control would round its stored factor to
                # the number of digits displayed by the spin button.
                if spin.get_text() != slider["displayed"]:
                    spin.update()
        return not self._flush_factors()

    def _on_enabled_toggled(self, *_args):
        if self._loading or not self._supports_writes:
            return
        requested = self._enable_getter()
        if requested == bool(self._status.get("enabled", False)):
            # Resetting a switch from inside notify::active can emit another
            # notification after the status refresh returns.
            return
        cmd = "enable" if requested else "disable"
        result = self._run_wsf([cmd])
        self._refresh_all()
        if not result or result.returncode:
            self._show_toast(
                (result.stderr.strip() if result else "") or "Failed to change preload status."
            )
        elif self._status:
            # Not throttled: it may directly follow the toast that offers "Turn On".
            self._show_toast(
                "Preload available. Log out and back in to load it."
                if cmd == "enable" else "Preload cleared for new sessions. Log out to unload it."
            )

    # ── CLI plumbing ─────────────────────────────────────────────────

    @property
    def _supports_writes(self):
        return "preload_configured" in self._status and isinstance(
            self._status.get("saved_factors"), dict
        )

    def _run_wsf(self, args):
        if not self._cli_path or (
            args[0] in ("set", "enable", "disable") and not self._supports_writes
        ):
            return None
        try:
            return subprocess.run(
                [self._cli_path] + args,
                text=True,
                capture_output=True,
                check=False,
            )
        except OSError:
            return None

    def _get_version(self):
        # Single source of truth: ask the installed CLI, so the GUI can
        # never disagree with the wsf binary it drives.
        result = self._run_wsf(["version"])
        if result and result.returncode == 0 and result.stdout:
            parts = result.stdout.strip().split()
            if parts:
                return parts[-1]
        return None

    def _on_about(self, *_args):
        version = self._version or "unknown"
        kwargs = {
            "application_name": "Wayland Scroll Factor",
            "application_icon": APP_ID,
            "version": version,
            "developer_name": "Daniel Grasso",
            "website": "https://github.com/daniel-g-carrasco/wayland-scroll-factor",
            "issue_url": (
                "https://github.com/daniel-g-carrasco/"
                "wayland-scroll-factor/issues"
            ),
            "license_type": Gtk.License.MIT_X11,
        }
        # Adw.AboutDialog is the modern (libadwaita 1.5+) widget; fall back
        # to Adw.AboutWindow on older runtimes (Debian stable, etc.).
        if hasattr(Adw, "AboutDialog"):
            about = Adw.AboutDialog(**kwargs)
        else:
            about = Adw.AboutWindow(transient_for=self, **kwargs)
        # The old in-window "doctor" panel now lives where GNOME puts
        # diagnostics: About → Troubleshooting → Debugging Information,
        # with copy/save built in. Same `wsf doctor` output.
        doctor = self._run_wsf(["doctor"])
        if doctor and (doctor.stdout or doctor.stderr):
            about.set_debug_info(doctor.stdout or doctor.stderr)
            about.set_debug_info_filename("wsf-diagnostics.txt")
        if hasattr(Adw, "AboutDialog") and isinstance(about, Adw.AboutDialog):
            about.present(self)
        else:
            about.present()

    def _find_wsf(self):
        sibling = os.path.join(os.path.dirname(os.path.realpath(__file__)), "wsf")
        if os.path.isfile(sibling) and os.access(sibling, os.X_OK):
            return sibling
        path = shutil.which("wsf")
        if path:
            return path
        home = os.path.expanduser("~")
        fallback = os.path.join(home, ".local", "bin", "wsf")
        if os.path.exists(fallback) and os.access(fallback, os.X_OK):
            return fallback
        return None

    # ── status refresh ───────────────────────────────────────────────

    def _factor_overridden(self, key):
        mask = self._status.get("gnome_shell_factor_overrides", 0)
        return bool(mask & (1 << tuple(CLI_MAP).index(key)))

    @property
    def _mapped_in_shell(self):
        return bool(
            self._status.get("gnome_shell_same_session")
            and self._status.get("gnome_shell_library_mapped")
        )

    @property
    def _preload_off(self):
        """Saved factors reach nothing: not now, and not after the next login."""
        status = self._status
        return not (
            status.get("enabled")
            or self._mapped_in_shell
            # The preload state is unknown, so do not claim that it is off.
            or status.get("env_file_error")
            or not status.get("user_manager_readable", True)
            # Hyprland applies the scroll factor without the preload.
            or status.get("hyprland", {}).get("running")
        )

    def _refresh_all(self):
        result = self._run_wsf(["status", "--json"])
        data = None
        if result and result.returncode == 0:
            try:
                data = json.loads(result.stdout)
            except json.JSONDecodeError:
                pass

        self._status = data if isinstance(data, dict) else {}
        self._loading = True
        if not isinstance(data, dict):
            self._enabled_row.set_subtitle("Preload status unavailable")
            self._enable_sensitive(False)
            for slider in self._sliders.values():
                slider["row"].set_sensitive(False)
            self._loading = False
            self._show_status_error_toast("Unable to read status from wsf.")
            return

        supports_edit = self._supports_writes
        factors = data.get("saved_factors", data.get("factors", data))
        config_ok = data.get("config_status") != "error"
        confirmed_shell = self._mapped_in_shell
        for key, slider in self._sliders.items():
            value = self._pending_factors.get(key, factors.get(f"{key}_factor", DEFAULT_FACTOR))
            if config_ok:
                self._set_slider_value(key, value)
            slider["row"].set_sensitive(config_ok and supports_edit)
            if not supports_edit:
                subtitle = "Update wsf to edit factors safely"
            elif not config_ok:
                subtitle = "Saved factor unavailable"
            elif confirmed_shell and self._factor_overridden(key):
                subtitle = "Overridden by the GNOME Shell environment"
            else:
                subtitle = ""
            slider["row"].set_subtitle(subtitle)

        enabled = bool(data.get("enabled", False))
        available = data.get("preload_available", data.get("user_manager_preload_matches", False))
        self._enable_setter(enabled)
        self._enable_sensitive(supports_edit and not data.get("env_file_error", False))
        if not supports_edit:
            subtitle = "Update wsf to change the preload safely"
        elif data.get("env_file_error"):
            subtitle = "Environment file needs review"
        elif not data.get("user_manager_readable", True):
            subtitle = "User manager status unavailable"
        elif confirmed_shell and data.get("gnome_shell_library_deleted"):
            subtitle = "GNOME Shell has mapped a removed library"
        elif confirmed_shell and not available:
            subtitle = "GNOME Shell still has WSF mapped"
        elif confirmed_shell:
            subtitle = "WSF is mapped in this GNOME session"
        elif available:
            subtitle = "Available for the next login"
        elif enabled:
            subtitle = "Configured preload needs review"
        elif self._preload_off:
            subtitle = "Off: saved speeds have no effect until you turn this on"
        else:
            subtitle = "Disabled for new sessions"
        self._enabled_row.set_subtitle(subtitle)
        self._loading = False

    # ── toasts ───────────────────────────────────────────────────────

    def _show_apply_toast(self, message, action=None):
        now_ms = GLib.get_monotonic_time() // 1000
        if now_ms - self._last_apply_toast_at < APPLY_TOAST_THROTTLE_MS:
            return
        self._last_apply_toast_at = now_ms
        self._show_toast(message, action)

    def _show_status_error_toast(self, message):
        if self._loading:
            return
        now_ms = GLib.get_monotonic_time() // 1000
        if now_ms - self._last_status_toast_at < STATUS_TOAST_THROTTLE_MS:
            return
        self._last_status_toast_at = now_ms
        self._show_toast(message)

    def _show_toast(self, message, action=None):
        toast = Adw.Toast.new(message)
        if action:
            label, callback = action
            toast.set_button_label(label)
            toast.connect("button-clicked", callback)
        self._toast_overlay.add_toast(toast)


class WsfApp(Adw.Application):
    def __init__(self):
        super().__init__(application_id=APP_ID)

    def do_activate(self):
        if not self.get_active_window():
            WsfWindow(self)
        self.get_active_window().present()


def main():
    app = WsfApp()
    return app.run(None)


if __name__ == "__main__":
    raise SystemExit(main())
