#define _GNU_SOURCE

#include "wsf_config.h"
#include "wsf_proc.h"
#include "wsf_ld_preload.h"
#include "wsf_session.h"

#include <dirent.h>
#include <errno.h>
#include <ctype.h>
#include <dlfcn.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static bool wsf_run_command(const char *cmd, char *buf, size_t len);
#if defined(WSF_ENABLE_HYPRLAND) && WSF_ENABLE_HYPRLAND
static bool wsf_run_command_ok(const char *cmd);
#endif
static int wsf_apply(bool explicit);
static void wsf_print_factors_json(const struct wsf_effective_factors *factors);

/* Project version, injected by meson (-DWSF_VERSION="x.y.z"). The
 * fallback keeps a hand-run gcc build compiling. */
#ifndef WSF_VERSION
#define WSF_VERSION "unknown"
#endif

/* Injected by meson when configured with -Dhyprland=enabled; the
 * fallback keeps hyprland support compiled out by default. */
#ifndef WSF_ENABLE_HYPRLAND
#define WSF_ENABLE_HYPRLAND 0
#endif

#define WSF_HYPRLAND_SCROLL_FACTOR_MAX 2.0

enum wsf_hyprland_scroll_apply_method {
	WSF_HYPRLAND_SCROLL_APPLY_NONE = 0,
	WSF_HYPRLAND_SCROLL_APPLY_KEYWORD,
	WSF_HYPRLAND_SCROLL_APPLY_EVAL
};

struct wsf_runtime_state {
	bool user_manager_ld_preload_present;
	bool user_manager_matches;
	bool gnome_shell_found;
	bool gnome_shell_same_session;
	bool gnome_shell_maps_readable;
	bool gnome_shell_library_deleted;
	bool gnome_shell_environment_readable;
	unsigned gnome_shell_overrides;
	bool gnome_shell_ld_preload_present;
	bool gnome_shell_ld_preload_matches;
	bool gnome_shell_library_mapped;
	bool hyprland_found;
	bool hyprland_ld_preload_present;
	bool hyprland_ld_preload_matches;
	bool hyprland_library_mapped;
	bool hyprland_targets_present;
	bool hyprland_gestures_only_present;
	bool hyprland_gestures_present;
	bool hyprland_defer_prune_present;
	pid_t gnome_shell_pid;
	pid_t hyprland_pid;
	char user_manager_ld_preload[WSF_ENV_VALUE_MAX];
	char gnome_shell_ld_preload[WSF_ENV_VALUE_MAX];
	char hyprland_ld_preload[WSF_ENV_VALUE_MAX];
	char hyprland_targets[256];
	char hyprland_gestures_only[64];
	char hyprland_gestures[64];
	char hyprland_defer_prune[64];
};

struct wsf_hyprland_state {
	bool session_hint;
	bool hyprctl_found;
	bool running;
	bool touchpad_scroll_found;
	bool lua_eval_supported;
	double touchpad_scroll_factor;
	enum wsf_hyprland_scroll_apply_method scroll_apply_method;
	char version[256];
};

static void wsf_runtime_state_collect(
	struct wsf_runtime_state *state,
	const char *lib_path,
	const struct wsf_manager *manager
);

/*
 * Hyprland support is an unsupported opt-in module: it has no maintainer
 * coverage, so it is compiled out by default. Build with
 * -Dhyprland=enabled to restore it. The #else branch provides no-op
 * stubs with the same signatures so call sites stay unchanged.
 */
#if WSF_ENABLE_HYPRLAND

static bool wsf_string_contains(const char *haystack, const char *needle) {
	return haystack != NULL && needle != NULL && strstr(haystack, needle) != NULL;
}

static bool wsf_hyprland_session_hint(void) {
	const char *desktop = getenv("XDG_CURRENT_DESKTOP");
	const char *current_desktop = getenv("XDG_SESSION_DESKTOP");
	const char *signature = getenv("HYPRLAND_INSTANCE_SIGNATURE");

	if (signature != NULL && signature[0] != '\0') {
		return true;
	}

	return wsf_string_contains(desktop, "Hyprland") ||
		wsf_string_contains(current_desktop, "Hyprland");
}

static bool wsf_hyprland_get_touchpad_scroll_factor(double *out_factor) {
	char raw[64];
	char *end = NULL;
	double value = 0.0;

	if (out_factor == NULL) {
		return false;
	}

	if (!wsf_run_command(
		"hyprctl getoption input:touchpad:scroll_factor 2>/dev/null | awk '/float:/ {print $2; exit}'",
		raw,
		sizeof(raw))) {
		return false;
	}

	errno = 0;
	value = strtod(raw, &end);
	if (raw == end || errno == ERANGE) {
		return false;
	}

	*out_factor = value;
	return true;
}

static bool wsf_hyprland_factor_close(double left, double right) {
	double diff = left - right;

	if (diff < 0.0) {
		diff = -diff;
	}

	return diff <= 0.0005;
}

static const char *wsf_hyprland_scroll_apply_method_name(
	enum wsf_hyprland_scroll_apply_method method
) {
	switch (method) {
	case WSF_HYPRLAND_SCROLL_APPLY_KEYWORD:
		return "keyword";
	case WSF_HYPRLAND_SCROLL_APPLY_EVAL:
		return "lua-eval";
	case WSF_HYPRLAND_SCROLL_APPLY_NONE:
	default:
		return "none";
	}
}

static bool wsf_hyprland_lua_eval_supported(void) {
	return wsf_run_command_ok(
		"out=$(hyprctl eval 'hl.config({})' 2>&1); "
		"rc=$?; "
		"case \"$out\" in "
		"*'eval is only supported'*|*'unknown request'*|*'not supported'*) exit 1;; "
		"esac; "
		"exit \"$rc\""
	);
}

static void wsf_hyprland_state_collect(struct wsf_hyprland_state *state) {
	if (state == NULL) {
		return;
	}

	memset(state, 0, sizeof(*state));
	state->session_hint = wsf_hyprland_session_hint();
	state->hyprctl_found = wsf_run_command_ok("command -v hyprctl >/dev/null 2>&1");
	state->running = wsf_run_command(
		"hyprctl version 2>/dev/null",
		state->version,
		sizeof(state->version)
	);
	if (state->running) {
		state->touchpad_scroll_found = wsf_hyprland_get_touchpad_scroll_factor(
			&state->touchpad_scroll_factor
		);
		state->lua_eval_supported = wsf_hyprland_lua_eval_supported();
		state->scroll_apply_method = state->lua_eval_supported ?
			WSF_HYPRLAND_SCROLL_APPLY_EVAL :
			WSF_HYPRLAND_SCROLL_APPLY_KEYWORD;
	}
}

static double wsf_hyprland_clamp_scroll_factor(double factor, bool *clamped) {
	if (clamped != NULL) {
		*clamped = false;
	}

	if (factor > WSF_HYPRLAND_SCROLL_FACTOR_MAX) {
		if (clamped != NULL) {
			*clamped = true;
		}
		return WSF_HYPRLAND_SCROLL_FACTOR_MAX;
	}

	return factor;
}

static bool wsf_hyprland_apply_touchpad_scroll_keyword(double factor) {
	char cmd[256];

	if (snprintf(
		cmd,
		sizeof(cmd),
		"hyprctl keyword input:touchpad:scroll_factor %.4f >/dev/null 2>&1",
		factor
	) >= (int) sizeof(cmd)) {
		return false;
	}

	return wsf_run_command_ok(cmd);
}

static bool wsf_hyprland_apply_touchpad_scroll_eval(double factor) {
	char cmd[512];

	if (snprintf(
		cmd,
		sizeof(cmd),
		"hyprctl eval 'hl.config({ input = { touchpad = { scroll_factor = %.4f } } })' >/dev/null 2>&1",
		factor
	) >= (int) sizeof(cmd)) {
		return false;
	}

	return wsf_run_command_ok(cmd);
}

static bool wsf_hyprland_apply_touchpad_scroll_with_method(
	double factor,
	enum wsf_hyprland_scroll_apply_method method
) {
	double live_factor = 0.0;
	bool command_ok = false;

	switch (method) {
	case WSF_HYPRLAND_SCROLL_APPLY_KEYWORD:
		command_ok = wsf_hyprland_apply_touchpad_scroll_keyword(factor);
		break;
	case WSF_HYPRLAND_SCROLL_APPLY_EVAL:
		command_ok = wsf_hyprland_apply_touchpad_scroll_eval(factor);
		break;
	case WSF_HYPRLAND_SCROLL_APPLY_NONE:
	default:
		return false;
	}

	if (!command_ok) {
		return false;
	}

	if (!wsf_hyprland_get_touchpad_scroll_factor(&live_factor)) {
		return false;
	}

	return wsf_hyprland_factor_close(live_factor, factor);
}

static int wsf_hyprland_apply_touchpad_scroll(double factor, bool verbose) {
	struct wsf_hyprland_state state;
	double applied_factor = 0.0;
	bool clamped = false;
	enum wsf_hyprland_scroll_apply_method preferred =
		WSF_HYPRLAND_SCROLL_APPLY_NONE;
	enum wsf_hyprland_scroll_apply_method fallback =
		WSF_HYPRLAND_SCROLL_APPLY_NONE;
	enum wsf_hyprland_scroll_apply_method used =
		WSF_HYPRLAND_SCROLL_APPLY_NONE;

	wsf_hyprland_state_collect(&state);
	if (!state.running) {
		if (verbose && state.session_hint) {
			fprintf(stderr, "hyprland native backend unavailable: hyprctl is not connected to a running Hyprland session.\n");
		}
		return state.session_hint ? -1 : 0;
	}

	applied_factor = wsf_hyprland_clamp_scroll_factor(factor, &clamped);

	preferred = state.scroll_apply_method;
	fallback = preferred == WSF_HYPRLAND_SCROLL_APPLY_EVAL ?
		WSF_HYPRLAND_SCROLL_APPLY_KEYWORD :
		WSF_HYPRLAND_SCROLL_APPLY_EVAL;

	if (wsf_hyprland_apply_touchpad_scroll_with_method(
		applied_factor,
		preferred
	)) {
		used = preferred;
	} else if (wsf_hyprland_apply_touchpad_scroll_with_method(
		applied_factor,
		fallback
	)) {
		used = fallback;
	}

	if (used == WSF_HYPRLAND_SCROLL_APPLY_NONE) {
		if (verbose) {
			fprintf(
				stderr,
				"failed to apply Hyprland input:touchpad:scroll_factor; tried keyword and lua-eval backends.\n"
			);
		}
		return -1;
	}

	if (verbose) {
		printf(
			"hyprland native scroll applied via %s: input:touchpad:scroll_factor=%.4f\n",
			wsf_hyprland_scroll_apply_method_name(used),
			applied_factor
		);
		if (clamped) {
			printf(
				"hyprland note: requested %.4f, clamped to %.4f (Hyprland native range).\n",
				factor,
				WSF_HYPRLAND_SCROLL_FACTOR_MAX
			);
		}
	}

	return 1;
}

#else /* !WSF_ENABLE_HYPRLAND */

static const char *wsf_hyprland_scroll_apply_method_name(
	enum wsf_hyprland_scroll_apply_method method
) {
	(void) method;
	return "none";
}

static void wsf_hyprland_state_collect(struct wsf_hyprland_state *state) {
	if (state == NULL) {
		return;
	}

	memset(state, 0, sizeof(*state));
}

static int wsf_hyprland_apply_touchpad_scroll(double factor, bool verbose) {
	(void) factor;
	(void) verbose;
	return 0;
}

#endif /* WSF_ENABLE_HYPRLAND */

static void wsf_print_usage(const char *prog) {
	fprintf(stderr, "Usage: %s <command> [args]\n", prog);
	fprintf(stderr, "Commands:\n");
	fprintf(stderr, "  set <factor>   Set scroll factor (%.2f-%.2f)\n",
		WSF_FACTOR_MIN,
		WSF_FACTOR_MAX
	);
	fprintf(stderr, "  set [options]  Set per-axis/gesture factors\n");
	fprintf(stderr, "    --scroll-vertical <factor>\n");
	fprintf(stderr, "    --scroll-horizontal <factor>\n");
	fprintf(stderr, "    --pinch-zoom <factor>\n");
	fprintf(stderr, "    --pinch-rotate <factor>\n");
	fprintf(stderr, "    --factor <factor>\n");
	fprintf(stderr, "  get [--json]   Print effective factors\n");
	fprintf(stderr, "  apply          Apply supported live compositor backends\n");
	fprintf(stderr, "  enable         Enable preload via environment.d\n");
	fprintf(stderr, "  repair         Repair preload setup and report remaining session work\n");
	fprintf(stderr, "  disable        Disable preload via environment.d\n");
	fprintf(stderr, "    --before-uninstall LIBRARY ...  Check only the given installation\n");
	fprintf(stderr, "    --remove-installation PREFIX LIBRARY ...  Check and remove a user installation\n");
	fprintf(stderr, "  status [--json] Show current status\n");
	fprintf(stderr, "  doctor [--json] Print diagnostics\n");
	fprintf(stderr, "  version        Print the wayland-scroll-factor version\n");
}

static int wsf_cmd_set(int argc, char **argv) {
	static const char *const options[WSF_FACTOR_COUNT] = {
		[WSF_FACTOR_LEGACY] = "--factor",
		[WSF_FACTOR_SCROLL_VERTICAL] = "--scroll-vertical",
		[WSF_FACTOR_SCROLL_HORIZONTAL] = "--scroll-horizontal",
		[WSF_FACTOR_PINCH_ZOOM] = "--pinch-zoom",
		[WSF_FACTOR_PINCH_ROTATE] = "--pinch-rotate",
	};
	struct wsf_config_values updates;
	wsf_config_values_init(&updates);

	if (argc == 3 && argv[2][0] != '-') {
		if (!wsf_parse_factor(argv[2], &updates.values[WSF_FACTOR_LEGACY], false)) {
			fprintf(stderr, "Invalid factor: %s\n", argv[2]);
			return 1;
		}
		updates.present[WSF_FACTOR_LEGACY] = true;
	} else {
		for (int i = 2; i < argc; i += 2) {
			int key = 0;
			while (key < WSF_FACTOR_COUNT && strcmp(argv[i], options[key]) != 0) {
				key++;
			}
			if (key == WSF_FACTOR_COUNT) {
				fprintf(stderr, "Unknown option for set: %s\n", argv[i]);
				return 1;
			}
			if (i + 1 >= argc || !wsf_parse_factor(argv[i + 1], &updates.values[key], false)) {
				fprintf(stderr, "Invalid factor for %s.\n", argv[i]);
				return 1;
			}
			updates.present[key] = true;
		}
	}

	if (wsf_config_write_updates(&updates, wsf_debug_enabled()) != 0) {
		fprintf(stderr, "Failed to write config: %s\n", strerror(errno));
		return 1;
	}

	puts("config updated");
	if (updates.present[WSF_FACTOR_LEGACY] || updates.present[WSF_FACTOR_SCROLL_VERTICAL] ||
		updates.present[WSF_FACTOR_SCROLL_HORIZONTAL]) {
		return wsf_apply(false);
	}
	return 0;
}

#if WSF_ENABLE_HYPRLAND
static bool wsf_factor_differs(double a, double b) {
	double diff = a - b;

	if (diff < 0.0) {
		diff = -diff;
	}

	return diff > 0.0001;
}
#endif

static int wsf_apply(bool explicit) {
	struct wsf_effective_factors factors;
	int status = wsf_effective_factors(&factors, false);
	if (status == WSF_CONFIG_ERROR) {
		fprintf(stderr, "Failed to read config.\n");
		return 1;
	}
	if (!factors.has_scroll_preference &&
		!(factors.overrides & (WSF_OVERRIDE_SCROLL_VERTICAL | WSF_OVERRIDE_SCROLL_HORIZONTAL))) {
		if (explicit) {
			puts("no WSF scroll config found; nothing to apply");
		}
		return 0;
	}

	int applied = wsf_hyprland_apply_touchpad_scroll(factors.scroll_vertical, true);
	if (applied < 0) {
		if (!explicit) {
			fprintf(stderr, "Factors were saved; live application failed.\n");
		}
		return 1;
	}
#if WSF_ENABLE_HYPRLAND
	if (applied > 0 && wsf_factor_differs(factors.scroll_vertical, factors.scroll_horizontal)) {
		printf("hyprland note: native backend has one touchpad scroll factor; using scroll_vertical_factor=%.4f.\n",
			factors.scroll_vertical);
	}
#endif
	if (applied == 0 && explicit) {
		puts("no live native compositor backend detected");
		puts("hint: on GNOME, use `wsf enable` and log out/in so the preload can load into gnome-shell.");
	}
	return 0;
}

static int wsf_cmd_get(bool json) {
	struct wsf_effective_factors factors;
	int status = wsf_effective_factors(&factors, false);

	if (status == WSF_CONFIG_ERROR) {
		fprintf(stderr, "Failed to read config.\n");
		return 1;
	}
	if (json) {
		wsf_print_factors_json(&factors);
		putchar('\n');
		return 0;
	}

	printf("scroll_vertical_factor=%.4f\n", factors.scroll_vertical);
	printf("scroll_horizontal_factor=%.4f\n", factors.scroll_horizontal);
	printf("pinch_zoom_factor=%.4f\n", factors.pinch_zoom);
	printf("pinch_rotate_factor=%.4f\n", factors.pinch_rotate);
	return 0;
}

static int wsf_cmd_enable(bool repair) {
	char library[PATH_MAX];
	if (!wsf_library_path(library, sizeof(library)) || !wsf_preload_path_valid(library)) {
		fprintf(stderr, "The library path must be absolute and contain no spaces, preload separators or environment syntax.\n");
		return 1;
	}
	int result = wsf_session_change(library, 0, NULL, NULL);
	if (repair) {
		struct wsf_hyprland_state hyprland;
		wsf_hyprland_state_collect(&hyprland);
		if (hyprland.running && wsf_apply(true) != 0) {
			return 1;
		}
	}
	return result;
}

static void wsf_print_factor_status(int status) {
	switch (status) {
	case WSF_CONFIG_OK:
		printf("config");
		break;
	case WSF_CONFIG_MISSING:
		printf("default");
		break;
	case WSF_CONFIG_INVALID:
		printf("invalid->default");
		break;
	default:
		printf("error");
		break;
	}
}

static void wsf_print_json_string(const char *value) {
	const unsigned char *cursor = (const unsigned char *) value;

	if (value == NULL) {
		printf("null");
		return;
	}

	printf("\"");
	while (*cursor != '\0') {
		switch (*cursor) {
		case '\"':
			printf("\\\"");
			break;
		case '\\':
			printf("\\\\");
			break;
		case '\n':
			printf("\\n");
			break;
		case '\r':
			printf("\\r");
			break;
		case '\t':
			printf("\\t");
			break;
		default:
			if (*cursor < 0x20) {
				printf("\\u%04x", (unsigned int) *cursor);
			} else {
				printf("%c", *cursor);
			}
			break;
		}
		cursor++;
	}
	printf("\"");
}

#if WSF_ENABLE_HYPRLAND

/* The JSON printers below emit their own trailing comma so that the
 * disabled-build stubs can print nothing without leaving a dangling
 * separator in the surrounding object. */
static void wsf_print_hyprland_json_field(
	const struct wsf_hyprland_state *state
) {
	printf("\"hyprland\":{");
	printf("\"session_hint\":%s,", state->session_hint ? "true" : "false");
	printf("\"hyprctl_found\":%s,", state->hyprctl_found ? "true" : "false");
	printf("\"running\":%s,", state->running ? "true" : "false");
	printf("\"version\":");
	if (state->running) {
		wsf_print_json_string(state->version);
	} else {
		wsf_print_json_string(NULL);
	}
	printf(",");
	printf("\"touchpad_scroll_factor\":");
	if (state->touchpad_scroll_found) {
		printf("%.4f", state->touchpad_scroll_factor);
	} else {
		printf("null");
	}
	printf(",");
	printf("\"lua_eval_supported\":%s,", state->lua_eval_supported ? "true" : "false");
	printf("\"scroll_apply_method\":");
	wsf_print_json_string(
		wsf_hyprland_scroll_apply_method_name(state->scroll_apply_method)
	);
	printf(",");
	printf("\"single_touchpad_scroll_factor\":true");
	printf("},");
}

static void wsf_print_hyprland_status(
	const struct wsf_hyprland_state *state,
	bool always
) {
	if (!always && !state->session_hint && !state->running) {
		return;
	}

	if (state->running) {
		printf("hyprland: running (%s)\n", state->version);
	} else if (state->hyprctl_found) {
		printf("hyprland: not running (hyprctl found)\n");
	} else if (state->session_hint) {
		printf("hyprland: session hinted, but hyprctl not found\n");
	} else {
		printf("hyprland: not detected\n");
	}

	if (state->touchpad_scroll_found) {
		printf(
			"hyprland touchpad scroll_factor: %.4f\n",
			state->touchpad_scroll_factor
		);
	}

	if (state->running) {
		printf(
			"hyprland config backend: %s\n",
			state->lua_eval_supported ? "lua" : "legacy"
		);
		printf(
			"hyprland scroll apply method: %s\n",
			wsf_hyprland_scroll_apply_method_name(state->scroll_apply_method)
		);
		printf("hyprland backend: native scroll apply available (single factor for vertical + horizontal)\n");
		printf("hyprland backend: native pinch zoom/rotate scaling not exposed\n");
	}
}

static void wsf_print_hyprland_preload_json_field(
	const struct wsf_runtime_state *runtime
) {
	printf("\"hyprland_preload\":{");
	printf("\"process_found\":%s,", runtime->hyprland_found ? "true" : "false");
	printf("\"pid\":%d,", runtime->hyprland_found ? (int) runtime->hyprland_pid : -1);
	printf("\"ld_preload\":");
	if (runtime->hyprland_ld_preload_present) {
		wsf_print_json_string(runtime->hyprland_ld_preload);
	} else {
		wsf_print_json_string(NULL);
	}
	printf(",");
	printf(
		"\"preload_matches\":%s,",
		runtime->hyprland_ld_preload_matches ? "true" : "false"
	);
	printf(
		"\"library_mapped\":%s,",
		runtime->hyprland_library_mapped ? "true" : "false"
	);
	printf("\"WSF_TARGETS\":");
	if (runtime->hyprland_targets_present) {
		wsf_print_json_string(runtime->hyprland_targets);
	} else {
		wsf_print_json_string(NULL);
	}
	printf(",");
	printf("\"WSF_HYPRLAND_GESTURES_ONLY\":");
	if (runtime->hyprland_gestures_only_present) {
		wsf_print_json_string(runtime->hyprland_gestures_only);
	} else {
		wsf_print_json_string(NULL);
	}
	printf(",");
	printf("\"WSF_HYPRLAND_GESTURES\":");
	if (runtime->hyprland_gestures_present) {
		wsf_print_json_string(runtime->hyprland_gestures);
	} else {
		wsf_print_json_string(NULL);
	}
	printf(",");
	printf("\"WSF_DEFER_PRUNE_UNTIL_TARGET\":");
	if (runtime->hyprland_defer_prune_present) {
		wsf_print_json_string(runtime->hyprland_defer_prune);
	} else {
		wsf_print_json_string(NULL);
	}
	printf("},");
}

static void wsf_print_hyprland_preload_status(
	const struct wsf_runtime_state *runtime,
	bool always
) {
	if (!always && !runtime->hyprland_found) {
		return;
	}

	if (!runtime->hyprland_found) {
		printf("hyprland gesture preload: not running\n");
		return;
	}

	printf("hyprland pid: %d\n", (int) runtime->hyprland_pid);
	if (runtime->hyprland_ld_preload_present) {
		printf(
			"hyprland LD_PRELOAD: %s (%s)\n",
			runtime->hyprland_ld_preload,
			runtime->hyprland_ld_preload_matches ? "includes WSF" : "does not include WSF"
		);
	} else {
		printf("hyprland LD_PRELOAD: not set\n");
	}
	printf(
		"hyprland library mapped: %s\n",
		runtime->hyprland_library_mapped ? "yes" : "no"
	);
	if (runtime->hyprland_targets_present) {
		printf("hyprland WSF_TARGETS: %s\n", runtime->hyprland_targets);
	}
	if (runtime->hyprland_gestures_only_present) {
		printf(
			"hyprland WSF_HYPRLAND_GESTURES_ONLY: %s\n",
			runtime->hyprland_gestures_only
		);
	}
	if (runtime->hyprland_gestures_present) {
		printf(
			"hyprland WSF_HYPRLAND_GESTURES: %s\n",
			runtime->hyprland_gestures
		);
	}
	if (runtime->hyprland_defer_prune_present) {
		printf(
			"hyprland WSF_DEFER_PRUNE_UNTIL_TARGET: %s\n",
			runtime->hyprland_defer_prune
		);
	}
	printf(
		"hyprland gesture preload: %s\n",
		runtime->hyprland_library_mapped ? "active" : "inactive"
	);
}

#else /* !WSF_ENABLE_HYPRLAND */

static void wsf_print_hyprland_json_field(
	const struct wsf_hyprland_state *state
) {
	(void) state;
}

static void wsf_print_hyprland_preload_json_field(
	const struct wsf_runtime_state *runtime
) {
	(void) runtime;
}

static void wsf_print_hyprland_status(
	const struct wsf_hyprland_state *state,
	bool always
) {
	(void) state;
	(void) always;
}

static void wsf_print_hyprland_preload_status(
	const struct wsf_runtime_state *runtime,
	bool always
) {
	(void) runtime;
	(void) always;
}

#endif /* WSF_ENABLE_HYPRLAND */

static const char *wsf_factor_status_name(int status) {
	switch (status) {
	case WSF_CONFIG_OK: return "config";
	case WSF_CONFIG_MISSING: return "default";
	case WSF_CONFIG_INVALID: return "invalid";
	default: return "error";
	}
}

static void wsf_print_factors_json(const struct wsf_effective_factors *factors) {
	printf("{\"scroll_vertical_factor\":%.4f,\"scroll_horizontal_factor\":%.4f,"
		"\"pinch_zoom_factor\":%.4f,\"pinch_rotate_factor\":%.4f,\"legacy_factor_used\":%s}",
		factors->scroll_vertical, factors->scroll_horizontal,
		factors->pinch_zoom, factors->pinch_rotate,
		factors->used_legacy_factor ? "true" : "false");
}

static const char *wsf_json_bool(bool value) {
	return value ? "true" : "false";
}

static void wsf_print_session(const struct wsf_session *session, const struct wsf_runtime_state *runtime,
	const char *library, bool lib_present, bool json) {
	bool manager_wsf = session->manager.readable &&
		(wsf_preload_contains(session->manager.preload, NULL) || runtime->user_manager_matches);
	char foreign[WSF_ENV_VALUE_MAX];
	unsigned entries = 0;
	bool available = lib_present && runtime->user_manager_matches &&
		wsf_preload_filter(session->manager.preload, library, foreign, sizeof(foreign), &entries) &&
		entries == 1;
	bool enabled = session->configured || session->legacy_configured || manager_wsf;

	if (json) {
		printf("\"enabled\":%s,\"env_file\":", wsf_json_bool(enabled));
		wsf_print_json_string(*session->path == '\0' ? NULL : session->path);
		printf(",\"env_file_present\":%s,\"env_file_error\":%s,",
			wsf_json_bool(session->present), wsf_json_bool(session->file_error));
		printf("\"preload_configured\":%s,\"preload_configured_matches\":%s,"
			"\"preload_legacy_configured\":%s,\"preload_other_libraries\":%s,",
			wsf_json_bool(session->configured), wsf_json_bool(session->configured_matches),
			wsf_json_bool(session->legacy_configured), wsf_json_bool(session->configured_other_preloads));
		printf("\"library\":");
		wsf_print_json_string(library);
		printf(",\"library_present\":%s,\"user_manager_readable\":%s,"
			"\"preload_available\":%s,\"user_manager_ld_preload\":",
			wsf_json_bool(lib_present), wsf_json_bool(session->manager.readable), wsf_json_bool(available));
		wsf_print_json_string(runtime->user_manager_ld_preload_present ?
			runtime->user_manager_ld_preload : NULL);
		printf(",\"user_manager_preload_matches\":%s,\"gnome_shell_found\":%s,"
			"\"gnome_shell_pid\":%d,\"gnome_shell_same_session\":%s,\"gnome_shell_ld_preload\":",
			wsf_json_bool(runtime->user_manager_matches), wsf_json_bool(runtime->gnome_shell_found),
			runtime->gnome_shell_found ? (int) runtime->gnome_shell_pid : -1,
			wsf_json_bool(runtime->gnome_shell_same_session));
		wsf_print_json_string(runtime->gnome_shell_ld_preload_present ? runtime->gnome_shell_ld_preload : NULL);
		printf(",\"gnome_shell_preload_matches\":%s,\"gnome_shell_library_mapped\":%s,"
			"\"gnome_shell_maps_readable\":%s,\"gnome_shell_library_deleted\":%s,"
			"\"gnome_shell_environment_readable\":%s,\"gnome_shell_factor_overrides\":%u,",
			wsf_json_bool(runtime->gnome_shell_ld_preload_matches),
			wsf_json_bool(runtime->gnome_shell_library_mapped),
			wsf_json_bool(runtime->gnome_shell_maps_readable),
			wsf_json_bool(runtime->gnome_shell_library_deleted),
			wsf_json_bool(runtime->gnome_shell_environment_readable), runtime->gnome_shell_overrides);
		return;
	}

	printf("enabled: %s\n", enabled ? "yes" : "no");
	printf("env file: %s (%s)\n", *session->path != '\0' ? session->path : "(unavailable)",
		session->file_error ? "unreadable or unsupported" : session->configured ?
		(session->configured_matches ? "WSF configured" : "WSF path needs review") :
		session->present ? "no WSF entry" : "missing");
	if (session->legacy_configured) {
		puts("legacy HOME/.config environment.d contains a WSF entry outside the manager's configuration directory");
	}
	printf("library: %s (%s)\n", library, lib_present ? "present" : "missing");
	printf("user manager LD_PRELOAD: %s\n", !session->manager.readable ? "unknown" :
		runtime->user_manager_ld_preload_present ? runtime->user_manager_ld_preload : "not set");
	printf("preload available for a new session: %s\n", !session->manager.readable ?
		"unknown" : available ? "yes" : "no");
	if (runtime->gnome_shell_found) {
		printf("gnome-shell pid: %d (%s)\n", (int) runtime->gnome_shell_pid,
			runtime->gnome_shell_same_session ? "same session ID" : "same user, session unverified");
		printf("gnome-shell library mapped: %s%s\n",
			runtime->gnome_shell_library_mapped ? "yes" : runtime->gnome_shell_maps_readable ? "no" : "unknown",
			runtime->gnome_shell_library_deleted ? " (deleted file)" : "");
		if (runtime->gnome_shell_overrides != 0) {
			puts("gnome-shell factor overrides: active");
		}
	} else {
		puts("gnome-shell: no matching process found");
	}
	if (session->configured && !available && session->manager.readable) {
		puts("The file and user manager disagree. Check `wsf repair` and the session environment.");
	} else if (available && !runtime->gnome_shell_library_mapped) {
		puts("The manager supplies WSF. Log in again and check the new GNOME Shell.");
	}
}

static bool wsf_library_available(const char *library) {
	struct stat st;
	return wsf_preload_path_valid(library) && stat(library, &st) == 0 &&
		S_ISREG(st.st_mode) && access(library, R_OK) == 0;
}

static int wsf_cmd_status(bool json) {
	char library[PATH_MAX];
	if (!wsf_library_path(library, sizeof(library))) {
		fprintf(stderr, "Failed to resolve library path.\n");
		return 1;
	}
	struct wsf_session session;
	struct wsf_runtime_state runtime;
	struct wsf_hyprland_state hyprland;
	struct wsf_effective_factors factors;
	struct wsf_effective_factors saved;
	const char *config_path = wsf_config_path();
	int status = wsf_saved_factors(&saved, false);
	factors = saved;
	wsf_override_factors(&factors, false);
	wsf_session_read(&session, library);
	wsf_runtime_state_collect(&runtime, library, &session.manager);
	wsf_hyprland_state_collect(&hyprland);
	bool lib_present = wsf_library_available(library);
	bool config_present = config_path != NULL && access(config_path, F_OK) == 0;

	if (json) {
		printf("{\"wsf_version\":");
		wsf_print_json_string(WSF_VERSION);
		printf(",");
		wsf_print_session(&session, &runtime, library, lib_present, true);
		wsf_print_hyprland_json_field(&hyprland);
		wsf_print_hyprland_preload_json_field(&runtime);
		printf("\"config\":");
		wsf_print_json_string(config_path);
		printf(",\"config_present\":%s,\"config_status\":\"%s\",\"factor_overrides\":%u,\"factors\":",
			wsf_json_bool(config_present), wsf_factor_status_name(status), factors.overrides);
		wsf_print_factors_json(&factors);
		printf(",\"saved_factors\":");
		wsf_print_factors_json(&saved);
		puts("}");
		return 0;
	}

	printf("wsf version: %s\n", WSF_VERSION);
	wsf_print_session(&session, &runtime, library, lib_present, false);
	wsf_print_hyprland_status(&hyprland, false);
	wsf_print_hyprland_preload_status(&runtime, false);
	printf("config: %s (%s)\n", config_path == NULL ? "(unavailable)" : config_path,
		wsf_factor_status_name(status));
	printf("scroll_vertical_factor: %.4f\n", factors.scroll_vertical);
	printf("scroll_horizontal_factor: %.4f\n", factors.scroll_horizontal);
	printf("pinch_zoom_factor: %.4f\n", factors.pinch_zoom);
	printf("pinch_rotate_factor: %.4f\n", factors.pinch_rotate);
	printf("legacy factor: %s\n", factors.used_legacy_factor ? "yes" : "no");
	if (factors.overrides) {
		puts("factor values include environment overrides from this process");
	}
	return 0;
}

static bool wsf_run_command(const char *cmd, char *buf, size_t len) {
	FILE *pipe = NULL;
	int rc = 0;

	if (buf == NULL || len == 0) {
		return false;
	}

	buf[0] = '\0';
	pipe = popen(cmd, "r");
	if (pipe == NULL) {
		return false;
	}

	if (fgets(buf, (int) len, pipe) == NULL) {
		pclose(pipe);
		return false;
	}

	rc = pclose(pipe);
	if (rc == -1 || !WIFEXITED(rc) || WEXITSTATUS(rc) != 0) {
		buf[0] = '\0';
		return false;
	}

	buf[strcspn(buf, "\n")] = '\0';
	return true;
}

#if WSF_ENABLE_HYPRLAND
static bool wsf_run_command_ok(const char *cmd) {
	int rc = system(cmd);

	return rc == 0;
}

#endif

static bool wsf_read_pid_environ_value(pid_t pid, const char *key, char *buf, size_t len);

static bool wsf_find_newest_pid_by_name(const char *name, pid_t *out_pid, bool *same_session) {
	DIR *dir = NULL;
	struct dirent *entry = NULL;
	pid_t best = -1;
	bool best_same_session = false;
	const char *session = getenv("XDG_SESSION_ID");

	if (name == NULL || name[0] == '\0' || out_pid == NULL) {
		return false;
	}

	dir = opendir("/proc");
	if (dir == NULL) {
		return false;
	}

	while ((entry = readdir(dir)) != NULL) {
		char *end = NULL;
		long pid_long = 0;

		if (!isdigit((unsigned char) entry->d_name[0])) {
			continue;
		}

		pid_long = strtol(entry->d_name, &end, 10);
		if (entry->d_name[0] == '\0' || end == NULL || *end != '\0') {
			continue;
		}
		if (pid_long <= 0 || pid_long > INT_MAX) {
			continue;
		}
		char path[64];
		struct stat st;
		snprintf(path, sizeof(path), "/proc/%ld", pid_long);
		if (stat(path, &st) != 0 || st.st_uid != getuid() ||
			!wsf_proc_pid_matches((int) pid_long, name)) {
			continue;
		}

		char candidate_session[128];
		bool known_session = session != NULL && *session != '\0' &&
			wsf_read_pid_environ_value((pid_t) pid_long, "XDG_SESSION_ID",
				candidate_session, sizeof(candidate_session));
		if (known_session && strcmp(session, candidate_session) != 0) {
			continue;
		}
		if ((known_session && !best_same_session) ||
			(known_session == best_same_session && (pid_t) pid_long > best)) {
			best = (pid_t) pid_long;
			best_same_session = known_session;
		}
	}

	closedir(dir);

	if (best <= 0) {
		return false;
	}

	*out_pid = best;
	*same_session = best_same_session;
	return true;
}

static bool wsf_read_pid_environ_value(
	pid_t pid,
	const char *key,
	char *buf,
	size_t len
) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/environ", (int) pid);
	FILE *file = fopen(path, "r");
	if (file == NULL) {
		return false;
	}

	char *entry = NULL;
	size_t capacity = 0;
	size_t key_len = strlen(key);
	bool found = false;
	while (getdelim(&entry, &capacity, '\0', file) >= 0) {
		if (strncmp(entry, key, key_len) == 0 && entry[key_len] == '=') {
			const char *value = entry + key_len + 1;
			if (strlen(value) < len) {
				strcpy(buf, value);
				found = true;
			}
			break;
		}
	}
	free(entry);
	fclose(file);
	return found;
}

static bool wsf_pid_maps_contains(pid_t pid, bool *readable, bool *deleted) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/maps", (int) pid);
	FILE *file = fopen(path, "r");
	if (file == NULL) {
		return false;
	}
	char *line = NULL;
	size_t capacity = 0;
	bool mapped = false;
	while (getline(&line, &capacity, file) >= 0) {
		char *entry = strchr(line, '/');
		if (entry == NULL) {
			continue;
		}
		entry[strcspn(entry, "\n")] = '\0';
		char *end = entry + strlen(entry);
		const char suffix[] = " (deleted)";
		bool unlinked = (size_t) (end - entry) >= sizeof(suffix) - 1 &&
			strcmp(end - (sizeof(suffix) - 1), suffix) == 0;
		if (unlinked) {
			end[-(int) (sizeof(suffix) - 1)] = '\0';
		}
		if (wsf_preload_is_wsf(entry, NULL)) {
			mapped = true;
			*deleted |= unlinked;
		}
	}
	*readable = !ferror(file);
	free(line);
	fclose(file);
	return mapped;
}

static unsigned wsf_pid_factor_overrides(pid_t pid, bool *readable) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/environ", (int) pid);
	FILE *file = fopen(path, "r");
	if (file == NULL) {
		return 0;
	}
	char *entry = NULL;
	size_t capacity = 0;
	unsigned overrides = 0;
	while (getdelim(&entry, &capacity, '\0', file) >= 0) {
		char *eq = strchr(entry, '=');
		if (eq != NULL) {
			*eq = '\0';
			overrides |= wsf_factor_override_mask(entry, eq + 1);
		}
	}
	*readable = !ferror(file);
	free(entry);
	fclose(file);
	return overrides;
}

static void wsf_runtime_state_collect(
	struct wsf_runtime_state *state,
	const char *lib_path,
	const struct wsf_manager *manager
) {
	memset(state, 0, sizeof(*state));
	if (manager->readable && manager->preload_present) {
		state->user_manager_ld_preload_present = true;
		strcpy(state->user_manager_ld_preload, manager->preload);
		state->user_manager_matches = wsf_preload_contains(manager->preload, lib_path);
	}

	if (wsf_find_newest_pid_by_name("gnome-shell", &state->gnome_shell_pid,
		&state->gnome_shell_same_session)) {
		state->gnome_shell_found = true;
		state->gnome_shell_ld_preload_present = wsf_read_pid_environ_value(
			state->gnome_shell_pid, "LD_PRELOAD", state->gnome_shell_ld_preload,
			sizeof(state->gnome_shell_ld_preload));
		state->gnome_shell_ld_preload_matches = wsf_preload_contains(
			state->gnome_shell_ld_preload, lib_path);
		state->gnome_shell_library_mapped = wsf_pid_maps_contains(state->gnome_shell_pid,
			&state->gnome_shell_maps_readable, &state->gnome_shell_library_deleted);
		state->gnome_shell_overrides = wsf_pid_factor_overrides(state->gnome_shell_pid,
			&state->gnome_shell_environment_readable);
	}

#if WSF_ENABLE_HYPRLAND
	bool same_session;
	if (wsf_find_newest_pid_by_name("Hyprland", &state->hyprland_pid, &same_session)) {
		state->hyprland_found = true;
		if (wsf_read_pid_environ_value(
			state->hyprland_pid,
			"LD_PRELOAD",
			state->hyprland_ld_preload,
			sizeof(state->hyprland_ld_preload))) {
			state->hyprland_ld_preload_present = true;
			state->hyprland_ld_preload_matches = wsf_preload_contains(
				state->hyprland_ld_preload,
				lib_path
			);
		}
		if (wsf_read_pid_environ_value(
			state->hyprland_pid,
			"WSF_TARGETS",
			state->hyprland_targets,
			sizeof(state->hyprland_targets))) {
			state->hyprland_targets_present = true;
		}
		if (wsf_read_pid_environ_value(
			state->hyprland_pid,
			"WSF_HYPRLAND_GESTURES_ONLY",
			state->hyprland_gestures_only,
			sizeof(state->hyprland_gestures_only))) {
			state->hyprland_gestures_only_present = true;
		}
		if (wsf_read_pid_environ_value(
			state->hyprland_pid,
			"WSF_HYPRLAND_GESTURES",
			state->hyprland_gestures,
			sizeof(state->hyprland_gestures))) {
			state->hyprland_gestures_present = true;
		}
		if (wsf_read_pid_environ_value(
			state->hyprland_pid,
			"WSF_DEFER_PRUNE_UNTIL_TARGET",
			state->hyprland_defer_prune,
			sizeof(state->hyprland_defer_prune))) {
			state->hyprland_defer_prune_present = true;
		}
		state->hyprland_library_mapped = wsf_pid_maps_contains(
			state->hyprland_pid,
			&(bool) {false}, &(bool) {false}
		);
	}
#endif
}

static bool wsf_find_libinput_from_ldconfig(char *buf, size_t len) {
	return wsf_run_command(
		"ldconfig -p 2>/dev/null | awk '/libinput\\.so/{print $4; exit}'",
		buf,
		len
	);
}

static void *wsf_open_libinput(void) {
	const char *candidates[] = {
		"libinput.so",
		"libinput.so.10",
		"libinput.so.11",
		"libinput.so.12",
		"libinput.so.9",
		"libinput.so.8",
		NULL
	};
	const char *sonames[] = {
		"libinput.so.10",
		"libinput.so.11",
		"libinput.so.12",
		"libinput.so",
		"libinput.so.9",
		"libinput.so.8",
		NULL
	};
	void *handle = NULL;
	char libdir[256];
	char libpath[512];
	char path[512];
	int i = 0;

	for (i = 0; candidates[i] != NULL; i++) {
		handle = dlopen(candidates[i], RTLD_LAZY | RTLD_LOCAL);
		if (handle != NULL) {
			return handle;
		}
	}

	if (wsf_run_command("pkg-config --variable=libdir libinput 2>/dev/null",
		libdir,
		sizeof(libdir))) {
		for (i = 0; sonames[i] != NULL; i++) {
			int written = snprintf(path, sizeof(path), "%s/%s", libdir, sonames[i]);
			if (written <= 0 || (size_t) written >= sizeof(path)) {
				continue;
			}
			handle = dlopen(path, RTLD_LAZY | RTLD_LOCAL);
			if (handle != NULL) {
				return handle;
			}
		}
	}

	if (wsf_find_libinput_from_ldconfig(libpath, sizeof(libpath))) {
		handle = dlopen(libpath, RTLD_LAZY | RTLD_LOCAL);
		if (handle != NULL) {
			return handle;
		}
	}

	return NULL;
}

static bool wsf_has_symbol(void *handle, const char *symbol) {
	const char *error = NULL;

	dlerror();
	(void) dlsym(handle, symbol);
	error = dlerror();

	return error == NULL;
}

struct wsf_symbol_status {
	bool libinput_found;
	bool scroll_value;
	bool scroll_v120;
	bool axis_value;
	bool axis_value_discrete;
	bool axis_source;
	bool base_event;
	bool event_type;
	bool gesture_scale;
	bool gesture_angle;
};

static void wsf_symbol_status(struct wsf_symbol_status *status) {
	void *handle = wsf_open_libinput();
	bool scroll_value = false;
	bool scroll_v120 = false;
	bool axis_value = false;
	bool axis_value_discrete = false;
	bool axis_source = false;
	bool base_event = false;
	bool event_type = false;
	bool gesture_scale = false;
	bool gesture_angle = false;

	status->libinput_found = handle != NULL;
	status->scroll_value = false;
	status->scroll_v120 = false;
	status->axis_value = false;
	status->axis_value_discrete = false;
	status->axis_source = false;
	status->base_event = false;
	status->event_type = false;
	status->gesture_scale = false;
	status->gesture_angle = false;

	if (handle != NULL) {
		scroll_value = wsf_has_symbol(handle, "libinput_event_pointer_get_scroll_value");
		scroll_v120 = wsf_has_symbol(handle, "libinput_event_pointer_get_scroll_value_v120");
		axis_value = wsf_has_symbol(handle, "libinput_event_pointer_get_axis_value");
		axis_value_discrete = wsf_has_symbol(
			handle,
			"libinput_event_pointer_get_axis_value_discrete"
		);
		axis_source = wsf_has_symbol(handle, "libinput_event_pointer_get_axis_source");
		base_event = wsf_has_symbol(handle, "libinput_event_pointer_get_base_event");
		event_type = wsf_has_symbol(handle, "libinput_event_get_type");
		gesture_scale = wsf_has_symbol(handle, "libinput_event_gesture_get_scale");
		gesture_angle = wsf_has_symbol(handle, "libinput_event_gesture_get_angle_delta");

		status->scroll_value = scroll_value;
		status->scroll_v120 = scroll_v120;
		status->axis_value = axis_value;
		status->axis_value_discrete = axis_value_discrete;
		status->axis_source = axis_source;
		status->base_event = base_event;
		status->event_type = event_type;
		status->gesture_scale = gesture_scale;
		status->gesture_angle = gesture_angle;

		dlclose(handle);
	}
}

static void wsf_doctor_symbols_print(const struct wsf_symbol_status *status) {
	if (!status->libinput_found) {
		printf("libinput symbols: unavailable (libinput.so not found)\n");
		printf("hint: ensure libinput is installed and reachable.\n");
		return;
	}

	printf(
		"libinput symbols: scroll_value=%s scroll_v120=%s axis_value=%s axis_discrete=%s axis_source=%s base_event=%s event_type=%s\n",
		status->scroll_value ? "yes" : "no",
		status->scroll_v120 ? "yes" : "no",
		status->axis_value ? "yes" : "no",
		status->axis_value_discrete ? "yes" : "no",
		status->axis_source ? "yes" : "no",
		status->base_event ? "yes" : "no",
		status->event_type ? "yes" : "no"
	);
	printf(
		"pinch hooks: scale=%s angle=%s\n",
		status->gesture_scale ? "yes" : "no",
		status->gesture_angle ? "yes" : "no"
	);
	printf("scroll filtering: GNOME continuous scroll fast path; v120/legacy axis source filter enabled\n");
	if (!status->axis_source) {
		printf("hint: axis source symbol missing; touchpad-only filter is inactive.\n");
	}
	if (!status->gesture_scale) {
		printf("hint: pinch zoom scaling unavailable; check libinput version.\n");
	}
}

static void wsf_print_kv(const char *key, const char *value) {
	printf("%s: %s\n", key, value != NULL ? value : "unknown");
}

static int wsf_cmd_doctor(bool json) {
	struct wsf_session wsf_session;
	char lib_path[PATH_MAX];
	char gnome[256];
	char libinput[256];
#if WSF_ENABLE_HYPRLAND
	char wsf_hyprland[512];
	char start_hyprland[512];
#endif
	const char *session = getenv("XDG_SESSION_TYPE");
	const char *desktop = getenv("XDG_CURRENT_DESKTOP");
	const char *config_path = wsf_config_path();
	struct wsf_effective_factors factors;
	int status = wsf_effective_factors(&factors, false);
	const char *env_factor = getenv("WSF_FACTOR");
	const char *env_scroll_vertical = getenv("WSF_SCROLL_VERTICAL_FACTOR");
	const char *env_scroll_horizontal = getenv("WSF_SCROLL_HORIZONTAL_FACTOR");
	const char *env_pinch_zoom = getenv("WSF_PINCH_ZOOM_FACTOR");
	const char *env_pinch_rotate = getenv("WSF_PINCH_ROTATE_FACTOR");
	const char *env_lib_path = getenv("WSF_LIB_PATH");
	const char *ld_preload = getenv("LD_PRELOAD");
	bool lib_present = false;
	bool config_present = false;
	struct wsf_symbol_status symbols;
	struct wsf_runtime_state runtime;
	struct wsf_hyprland_state hyprland;
#if WSF_ENABLE_HYPRLAND
	bool wsf_hyprland_found = false;
	bool start_hyprland_found = false;
#endif

	if (!wsf_library_path(lib_path, sizeof(lib_path))) {
		fprintf(stderr, "Failed to resolve library path.\n");
		return 1;
	}
	wsf_session_read(&wsf_session, lib_path);
	lib_present = wsf_library_available(lib_path);
	if (config_path != NULL) {
		config_present = access(config_path, F_OK) == 0;
	}

	wsf_symbol_status(&symbols);
	wsf_runtime_state_collect(&runtime, lib_path, &wsf_session.manager);
	wsf_hyprland_state_collect(&hyprland);
#if WSF_ENABLE_HYPRLAND
	wsf_hyprland_found = wsf_run_command(
		"command -v wsf-hyprland 2>/dev/null",
		wsf_hyprland,
		sizeof(wsf_hyprland)
	);
	start_hyprland_found = wsf_run_command(
		"command -v start-hyprland 2>/dev/null",
		start_hyprland,
		sizeof(start_hyprland)
	);
#endif

	if (json) {
		printf("{");
		printf("\"wsf_version\":");
		wsf_print_json_string(WSF_VERSION);
		printf(",");
		printf("\"session\":");
		wsf_print_json_string(session);
		printf(",");
		printf("\"desktop\":");
		wsf_print_json_string(desktop);
		printf(",");
		printf("\"gnome_shell\":");
		if (wsf_run_command("gnome-shell --version 2>/dev/null", gnome, sizeof(gnome))) {
			wsf_print_json_string(gnome);
		} else {
			wsf_print_json_string(NULL);
		}
		printf(",");
		printf("\"libinput_version\":");
		if (wsf_run_command("libinput --version 2>/dev/null", libinput, sizeof(libinput))) {
			wsf_print_json_string(libinput);
		} else {
			wsf_print_json_string(NULL);
		}
		printf(",");
		wsf_print_session(&wsf_session, &runtime, lib_path, lib_present, true);
		wsf_print_hyprland_json_field(&hyprland);
		wsf_print_hyprland_preload_json_field(&runtime);
#if WSF_ENABLE_HYPRLAND
		printf("\"hyprland_launch\":{");
		printf("\"wsf_hyprland\":");
		wsf_print_json_string(wsf_hyprland_found ? wsf_hyprland : NULL);
		printf(",");
		printf("\"start_hyprland\":");
		wsf_print_json_string(start_hyprland_found ? start_hyprland : NULL);
		printf(",");
		printf("\"recommended_start_hyprland_path\":%s",
			(wsf_hyprland_found && start_hyprland_found) ? "true" : "false"
		);
		printf("},");
#endif
		printf("\"config\":");
		wsf_print_json_string(config_path);
		printf(",");
		printf("\"config_present\":%s,", config_present ? "true" : "false");
		printf("\"config_status\":\"%s\",\"factors\":", wsf_factor_status_name(status));
		wsf_print_factors_json(&factors);
		printf(",");
		printf("\"env_overrides\":{");
		printf("\"WSF_FACTOR\":");
		wsf_print_json_string(env_factor);
		printf(",");
		printf("\"WSF_SCROLL_VERTICAL_FACTOR\":");
		wsf_print_json_string(env_scroll_vertical);
		printf(",");
		printf("\"WSF_SCROLL_HORIZONTAL_FACTOR\":");
		wsf_print_json_string(env_scroll_horizontal);
		printf(",");
		printf("\"WSF_PINCH_ZOOM_FACTOR\":");
		wsf_print_json_string(env_pinch_zoom);
		printf(",");
		printf("\"WSF_PINCH_ROTATE_FACTOR\":");
		wsf_print_json_string(env_pinch_rotate);
		printf(",");
		printf("\"WSF_LIB_PATH\":");
		wsf_print_json_string(env_lib_path);
		printf(",");
		printf("\"LD_PRELOAD\":");
		wsf_print_json_string(ld_preload);
		printf("},");
		printf("\"symbols\":{");
		printf("\"scroll_value\":%s,", symbols.scroll_value ? "true" : "false");
		printf("\"scroll_v120\":%s,", symbols.scroll_v120 ? "true" : "false");
		printf("\"axis_value\":%s,", symbols.axis_value ? "true" : "false");
		printf("\"axis_value_discrete\":%s,", symbols.axis_value_discrete ? "true" : "false");
		printf("\"axis_source\":%s,", symbols.axis_source ? "true" : "false");
		printf("\"base_event\":%s,", symbols.base_event ? "true" : "false");
		printf("\"event_type\":%s,", symbols.event_type ? "true" : "false");
		printf("\"gesture_scale\":%s,", symbols.gesture_scale ? "true" : "false");
		printf("\"gesture_angle\":%s", symbols.gesture_angle ? "true" : "false");
		printf("},");
		printf("\"scroll_axis_filter_enabled\":%s", symbols.axis_source ? "true" : "false");
		printf("}\n");
		return 0;
	}

	wsf_print_kv("wsf-version", WSF_VERSION);
	wsf_print_kv("session", session);
	wsf_print_kv("desktop", desktop);
	if (wsf_run_command("gnome-shell --version 2>/dev/null", gnome, sizeof(gnome))) {
		wsf_print_kv("gnome-shell", gnome);
	} else {
		wsf_print_kv("gnome-shell", "not found");
	}
	if (wsf_run_command("libinput --version 2>/dev/null", libinput, sizeof(libinput))) {
		wsf_print_kv("libinput", libinput);
	} else {
		wsf_print_kv("libinput", "not found (install libinput-tools)" );
	}

	wsf_print_session(&wsf_session, &runtime, lib_path, lib_present, false);
	wsf_print_hyprland_status(&hyprland, true);
	wsf_print_hyprland_preload_status(&runtime, true);
#if WSF_ENABLE_HYPRLAND
	if (wsf_hyprland_found) {
		printf("hyprland WSF launcher: %s\n", wsf_hyprland);
	} else {
		printf("hyprland WSF launcher: not found (install wsf-hyprland)\n");
	}
	if (start_hyprland_found) {
		printf("start-hyprland: %s\n", start_hyprland);
		printf("hyprland launch recommendation: start-hyprland --path %s -- ...\n",
			wsf_hyprland_found ? wsf_hyprland : "wsf-hyprland"
		);
	} else {
		printf("start-hyprland: not found\n");
	}
#endif
	if (config_path != NULL) {
		printf(
			"config: %s (%s)\n",
			config_path,
			config_present ? "present" : "missing"
		);
	}
	printf("scroll_vertical_factor: %.4f (", factors.scroll_vertical);
	wsf_print_factor_status(status);
	printf(")\n");
	printf("scroll_horizontal_factor: %.4f\n", factors.scroll_horizontal);
	printf("pinch_zoom_factor: %.4f\n", factors.pinch_zoom);
	printf("pinch_rotate_factor: %.4f\n", factors.pinch_rotate);
	printf("legacy factor: %s\n", factors.used_legacy_factor ? "yes" : "no");
	if (env_factor != NULL && env_factor[0] != '\0') {
		printf("WSF_FACTOR: %s (env override)\n", env_factor);
	}
	if (env_scroll_vertical != NULL && env_scroll_vertical[0] != '\0') {
		printf("WSF_SCROLL_VERTICAL_FACTOR: %s (env override)\n", env_scroll_vertical);
	}
	if (env_scroll_horizontal != NULL && env_scroll_horizontal[0] != '\0') {
		printf("WSF_SCROLL_HORIZONTAL_FACTOR: %s (env override)\n", env_scroll_horizontal);
	}
	if (env_pinch_zoom != NULL && env_pinch_zoom[0] != '\0') {
		printf("WSF_PINCH_ZOOM_FACTOR: %s (env override)\n", env_pinch_zoom);
	}
	if (env_pinch_rotate != NULL && env_pinch_rotate[0] != '\0') {
		printf("WSF_PINCH_ROTATE_FACTOR: %s (env override)\n", env_pinch_rotate);
	}
	if (env_lib_path != NULL && env_lib_path[0] != '\0') {
		printf("WSF_LIB_PATH: %s (env override)\n", env_lib_path);
	}
	if (ld_preload != NULL && ld_preload[0] != '\0') {
		printf("current process LD_PRELOAD: %s\n", ld_preload);
	}

	wsf_doctor_symbols_print(&symbols);
	if (hyprland.running) {
		printf(
			"runtime scroll apply: active via Hyprland %s backend\n",
			wsf_hyprland_scroll_apply_method_name(hyprland.scroll_apply_method)
		);
		if (runtime.hyprland_library_mapped) {
			printf("runtime gesture reload: active via Hyprland gestures-only preload\n");
		} else {
			printf("runtime gesture reload: inactive; launch Hyprland through wsf-hyprland to use pinch controls\n");
			printf("hint: `start-hyprland --path $(command -v wsf-hyprland) -- ...`\n");
			printf("hint: for tuigreet, `--remember-session` overrides `--cmd`; use `--session-wrapper $(command -v wsf-session-wrapper)` for selected/remembered sessions.\n");
		}
	}
	if (hyprland.running) {
		printf("note: Hyprland scroll changes apply live; restart Hyprland only to load/unload gesture preload\n");
	} else {
		printf("note: logout/login required after preload enable/disable\n");
	}
	return 0;
}

int main(int argc, char **argv) {
	const char *cmd = NULL;
	bool json = false;
	int i = 0;

	if (argc < 2) {
		wsf_print_usage(argv[0]);
		return 1;
	}

	cmd = argv[1];
	if (strcmp(cmd, "version") == 0 ||
	    strcmp(cmd, "--version") == 0 ||
	    strcmp(cmd, "-V") == 0) {
		printf("wayland-scroll-factor %s\n", WSF_VERSION);
		return 0;
	}
	if (strcmp(cmd, "set") == 0) {
		if (argc < 3) {
			fprintf(stderr, "Missing factor.\n");
			return 1;
		}
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--json") == 0) {
				fprintf(stderr, "Option --json is not valid for set.\n");
				return 1;
			}
		}
		return wsf_cmd_set(argc, argv);
	}
	if (strcmp(cmd, "get") == 0) {
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--json") == 0) {
				json = true;
			} else {
				fprintf(stderr, "Unknown option for get: %s\n", argv[i]);
				return 1;
			}
		}
		return wsf_cmd_get(json);
	}
	if (strcmp(cmd, "apply") == 0) {
		if (argc != 2) {
			fprintf(stderr, "Command apply does not accept arguments.\n");
			return 1;
		}
		return wsf_apply(true);
	}
	if (strcmp(cmd, "enable") == 0) {
		if (argc != 2) {
			fprintf(stderr, "Command enable does not accept arguments.\n");
			return 1;
		}
		return wsf_cmd_enable(false);
	}
	if (strcmp(cmd, "repair") == 0) {
		if (argc != 2) {
			fprintf(stderr, "Command repair does not accept arguments.\n");
			return 1;
		}
		return wsf_cmd_enable(true);
	}
	if (strcmp(cmd, "disable") == 0) {
		if (argc == 2) {
			return wsf_session_change(NULL, 0, NULL, NULL);
		}
		bool remove = argc >= 5 && strcmp(argv[2], "--remove-installation") == 0;
		if (remove || (argc >= 4 && strcmp(argv[2], "--before-uninstall") == 0)) {
			int first_library = remove ? 4 : 3;
			for (i = first_library; i < argc; i++) {
				if (argv[i][0] != '/' || strcmp(wsf_basename(argv[i]), WSF_PRELOAD_NAME) != 0) {
					fprintf(stderr, "Expected an absolute WSF library path.\n");
					return 1;
				}
			}
			return wsf_session_change(NULL, argc - first_library, argv + first_library,
				remove ? argv[3] : NULL);
		}
		fprintf(stderr, "Usage: wsf disable [--before-uninstall LIBRARY ... | --remove-installation PREFIX LIBRARY ...]\n");
		return 1;
	}
	if (strcmp(cmd, "status") == 0) {
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--json") == 0) {
				json = true;
			} else {
				fprintf(stderr, "Unknown option for status: %s\n", argv[i]);
				return 1;
			}
		}
		return wsf_cmd_status(json);
	}
	if (strcmp(cmd, "doctor") == 0) {
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--json") == 0) {
				json = true;
			} else {
				fprintf(stderr, "Unknown option for doctor: %s\n", argv[i]);
				return 1;
			}
		}
		return wsf_cmd_doctor(json);
	}

	fprintf(stderr, "Unknown command: %s\n", cmd);
	wsf_print_usage(argv[0]);
	return 1;
}
