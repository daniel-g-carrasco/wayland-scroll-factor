#define _GNU_SOURCE

#include "wsf_config.h"
#include "wsf_file.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void wsf_debug_log(bool debug, const char *fmt, ...) {
	if (!debug) {
		return;
	}

	va_list args;

	va_start(args, fmt);
	fprintf(stderr, "wsf: ");
	vfprintf(stderr, fmt, args);
	fprintf(stderr, "\n");
	va_end(args);
}

bool wsf_debug_enabled(void) {
	const char *env = getenv("WSF_DEBUG");

	return env != NULL && env[0] == '1';
}

static const char *wsf_home(void) {
	const char *home = getenv("HOME");

	if (home == NULL || home[0] == '\0') {
		return NULL;
	}

	return home;
}

const char *wsf_config_path(void) {
	static char path[PATH_MAX];
	const char *home = wsf_home();
	int written = 0;

	if (home == NULL) {
		return NULL;
	}

	written = snprintf(
		path,
		sizeof(path),
		"%s/.config/wayland-scroll-factor/config",
		home
	);
	if (written <= 0 || (size_t) written >= sizeof(path)) {
		return NULL;
	}

	return path;
}

bool wsf_parse_factor(const char *input, double *out_factor, bool allow_comment) {
	char *end = NULL;
	double value = 0.0;
	locale_t c_locale = (locale_t) 0;

	if (input == NULL || out_factor == NULL) {
		return false;
	}

	while (isspace((unsigned char) *input)) {
		input++;
	}

	errno = 0;
	c_locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t) 0);
	if (c_locale != (locale_t) 0) {
		value = strtod_l(input, &end, c_locale);
		freelocale(c_locale);
	} else {
		value = strtod(input, &end);
	}
	if (input == end || errno == ERANGE) {
		return false;
	}

	while (isspace((unsigned char) *end)) {
		end++;
	}

	if (*end != '\0' && !(allow_comment && *end == '#')) {
		return false;
	}

	if (!(value >= WSF_FACTOR_MIN && value <= WSF_FACTOR_MAX)) {
		return false;
	}
	*out_factor = value;
	return true;
}

static bool wsf_factor_in_range(double factor) {
	return factor >= WSF_FACTOR_MIN && factor <= WSF_FACTOR_MAX;
}

static int wsf_write_factor(FILE *file, double factor) {
	int whole = 0;
	int frac = 0;

	whole = (int) factor;
	frac = (int) (((factor - (double) whole) * 10000.0) + 0.5);
	if (frac >= 10000) {
		whole++;
		frac -= 10000;
	}

	return fprintf(file, "%d.%04d", whole, frac);
}

void wsf_config_values_init(struct wsf_config_values *values) {
	*values = (struct wsf_config_values) {0};
	for (int i = 0; i < WSF_FACTOR_COUNT; i++) {
		values->values[i] = WSF_FACTOR_DEFAULT;
	}
}

static const char *const factor_keys[WSF_FACTOR_COUNT] = {
	[WSF_FACTOR_LEGACY] = "factor",
	[WSF_FACTOR_SCROLL_VERTICAL] = "scroll_vertical_factor",
	[WSF_FACTOR_SCROLL_HORIZONTAL] = "scroll_horizontal_factor",
	[WSF_FACTOR_PINCH_ZOOM] = "pinch_zoom_factor",
	[WSF_FACTOR_PINCH_ROTATE] = "pinch_rotate_factor",
};

static int wsf_factor_key_at(const char *line, const char *end, const char **value) {
	while (line < end && isspace((unsigned char) *line)) {
		line++;
	}
	if (line == end || *line == '#') {
		return -1;
	}

	const char *eq = memchr(line, '=', (size_t) (end - line));
	if (eq == NULL) {
		return -1;
	}
	const char *key_end = eq;
	while (key_end > line && isspace((unsigned char) key_end[-1])) {
		key_end--;
	}
	for (int i = 0; i < WSF_FACTOR_COUNT; i++) {
		size_t len = strlen(factor_keys[i]);
		if ((size_t) (key_end - line) == len && strncmp(line, factor_keys[i], len) == 0) {
			*value = eq + 1;
			return i;
		}
	}
	return -1;
}

int wsf_config_read(struct wsf_config_values *out_values, bool debug) {
	wsf_config_values_init(out_values);
	const char *path = wsf_config_path();
	struct wsf_file file;
	if (path == NULL || !wsf_file_read(path, &file, false)) {
		wsf_debug_log(debug, "failed to read config: %s", path == NULL ?
			"HOME/path unavailable" : strerror(errno));
		return WSF_CONFIG_ERROR;
	}
	if (!file.present) {
		return WSF_CONFIG_MISSING;
	}

	bool found = false;
	bool invalid = false;
	char *line = file.data;
	while (*line != '\0') {
		char *end = line + strcspn(line, "\n");
		char terminator = *end;
		*end = '\0';
		const char *value;
		int key = wsf_factor_key_at(line, end, &value);
		double factor;
		if (key >= 0) {
			if (wsf_parse_factor(value, &factor, true)) {
				out_values->values[key] = factor;
				out_values->present[key] = true;
				found = true;
			} else {
				invalid = true;
			}
		}
		line = end + (terminator == '\n');
	}
	free(file.data);

	if (invalid) {
		wsf_debug_log(debug, "invalid config value");
		return WSF_CONFIG_INVALID;
	}
	return found ? WSF_CONFIG_OK : WSF_CONFIG_MISSING;
}

static const struct {
	const char *name;
	unsigned mask;
} factor_env[] = {
	{ "WSF_FACTOR", WSF_OVERRIDE_SCROLL_VERTICAL | WSF_OVERRIDE_SCROLL_HORIZONTAL },
	{ "WSF_SCROLL_VERTICAL_FACTOR", WSF_OVERRIDE_SCROLL_VERTICAL },
	{ "WSF_SCROLL_HORIZONTAL_FACTOR", WSF_OVERRIDE_SCROLL_HORIZONTAL },
	{ "WSF_PINCH_ZOOM_FACTOR", WSF_OVERRIDE_PINCH_ZOOM },
	{ "WSF_PINCH_ROTATE_FACTOR", WSF_OVERRIDE_PINCH_ROTATE },
};

unsigned wsf_factor_override_mask(const char *name, const char *value) {
	for (size_t i = 0; i < sizeof(factor_env) / sizeof(*factor_env); i++) {
		double factor;
		if (strcmp(factor_env[i].name, name) == 0 && wsf_parse_factor(value, &factor, true)) {
			return factor_env[i].mask;
		}
	}
	return 0;
}

int wsf_saved_factors(struct wsf_effective_factors *out_factors, bool debug) {
	struct wsf_config_values cfg;
	int status = wsf_config_read(&cfg, debug);
	double base = cfg.present[WSF_FACTOR_LEGACY] ? cfg.values[WSF_FACTOR_LEGACY] : WSF_FACTOR_DEFAULT;
	*out_factors = (struct wsf_effective_factors) {
		.scroll_vertical = cfg.present[WSF_FACTOR_SCROLL_VERTICAL] ? cfg.values[WSF_FACTOR_SCROLL_VERTICAL] : base,
		.scroll_horizontal = cfg.present[WSF_FACTOR_SCROLL_HORIZONTAL] ? cfg.values[WSF_FACTOR_SCROLL_HORIZONTAL] : base,
		.pinch_zoom = cfg.values[WSF_FACTOR_PINCH_ZOOM],
		.pinch_rotate = cfg.values[WSF_FACTOR_PINCH_ROTATE],
		.used_legacy_factor = cfg.present[WSF_FACTOR_LEGACY],
		.has_scroll_preference = cfg.present[WSF_FACTOR_LEGACY] ||
			cfg.present[WSF_FACTOR_SCROLL_VERTICAL] || cfg.present[WSF_FACTOR_SCROLL_HORIZONTAL],
	};
	return status;
}

void wsf_override_factors(struct wsf_effective_factors *out_factors, bool debug) {
	for (size_t i = 0; i < sizeof(factor_env) / sizeof(*factor_env); i++) {
		const char *value = getenv(factor_env[i].name);
		double factor;
		if (value == NULL || *value == '\0') {
			continue;
		}
		if (!wsf_parse_factor(value, &factor, true)) {
			wsf_debug_log(debug, "invalid %s override; ignoring", factor_env[i].name);
			continue;
		}
		unsigned mask = factor_env[i].mask;
		out_factors->overrides |= mask;
		if (i == 0) {
			out_factors->used_legacy_factor = true;
		}
		if (mask & WSF_OVERRIDE_SCROLL_VERTICAL) {
			out_factors->scroll_vertical = factor;
		}
		if (mask & WSF_OVERRIDE_SCROLL_HORIZONTAL) {
			out_factors->scroll_horizontal = factor;
		}
		if (mask & WSF_OVERRIDE_PINCH_ZOOM) {
			out_factors->pinch_zoom = factor;
		}
		if (mask & WSF_OVERRIDE_PINCH_ROTATE) {
			out_factors->pinch_rotate = factor;
		}
	}
}

int wsf_effective_factors(struct wsf_effective_factors *out_factors, bool debug) {
	int status = wsf_saved_factors(out_factors, debug);
	wsf_override_factors(out_factors, debug);
	return status;
}

static bool wsf_config_write_lines(FILE *out, const struct wsf_file *file,
	struct wsf_config_values updates) {
	bool seen[WSF_FACTOR_COUNT] = {false};
	const char *line = file->present ? file->data : "";
	while (*line != '\0') {
		const char *end = line + strcspn(line, "\n");
		const char *next = end + (*end == '\n');
		const char *value;
		int key = wsf_factor_key_at(line, end, &value);
		if (key >= 0 && (updates.present[key] ||
			(updates.present[WSF_FACTOR_LEGACY] &&
			(key == WSF_FACTOR_SCROLL_VERTICAL || key == WSF_FACTOR_SCROLL_HORIZONTAL)))) {
			while (value < end && isspace((unsigned char) *value)) {
				value++;
			}
			const char *suffix = value;
			while (suffix < end && *suffix != '#') {
				suffix++;
			}
			while (suffix > value && isspace((unsigned char) suffix[-1])) {
				suffix--;
			}
			double factor = updates.present[key] ?
				updates.values[key] : updates.values[WSF_FACTOR_LEGACY];
			if (fwrite(line, 1, (size_t) (value - line), out) != (size_t) (value - line) ||
				wsf_write_factor(out, factor) < 0 ||
				fwrite(suffix, 1, (size_t) (next - suffix), out) != (size_t) (next - suffix)) {
				return false;
			}
			seen[key] = true;
		} else if (fwrite(line, 1, (size_t) (next - line), out) != (size_t) (next - line)) {
			return false;
		}
		line = next;
	}

	bool newline_needed = file->size > 0 && file->data[file->size - 1] != '\n';
	for (int i = 0; i < WSF_FACTOR_COUNT; i++) {
		if (!updates.present[i] || seen[i]) {
			continue;
		}
		if ((newline_needed && fputc('\n', out) == EOF) ||
			fprintf(out, "%s=", factor_keys[i]) < 0 ||
			wsf_write_factor(out, updates.values[i]) < 0 || fputc('\n', out) == EOF) {
			return false;
		}
		newline_needed = false;
	}
	return true;
}

int wsf_config_write_updates(const struct wsf_config_values *updates, bool debug) {
	const char *path = wsf_config_path();
	char base[PATH_MAX];
	char dir[PATH_MAX];
	char lock_path[PATH_MAX];
	if (path == NULL ||
		snprintf(base, sizeof(base), "%s/.config", wsf_home()) >= (int) sizeof(base) ||
		snprintf(dir, sizeof(dir), "%s/wayland-scroll-factor", base) >= (int) sizeof(dir) ||
		snprintf(lock_path, sizeof(lock_path), "%s.lock", path) >= (int) sizeof(lock_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}

	for (int i = 0; i < WSF_FACTOR_COUNT; i++) {
		if (updates->present[i] && !wsf_factor_in_range(updates->values[i])) {
			errno = EINVAL;
			return -1;
		}
	}

	if (!wsf_file_ensure_dir(base) || !wsf_file_ensure_dir(dir)) {
		return -1;
	}
	int lock = wsf_file_lock(lock_path);
	if (lock < 0) {
		return -1;
	}

	struct wsf_file file;
	char *data = NULL;
	size_t size = 0;
	bool ok = wsf_file_read(path, &file, true);
	if (ok) {
		FILE *out = open_memstream(&data, &size);
		ok = out != NULL;
		if (out != NULL) {
			ok = wsf_config_write_lines(out, &file, *updates);
			if (fclose(out) != 0) {
				ok = false;
			}
		}
		if (ok) {
			ok = wsf_file_replace(path, &file, data, size);
		}
	}
	int error = errno;
	free(data);
	free(file.data);
	close(lock);
	if (!ok) {
		wsf_debug_log(debug, "failed to update %s: %s", path, strerror(error));
	}
	errno = error;
	return ok ? 0 : -1;
}
