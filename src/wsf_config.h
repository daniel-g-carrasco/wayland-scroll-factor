#ifndef WSF_CONFIG_H
#define WSF_CONFIG_H

#include <stdbool.h>

#define WSF_FACTOR_DEFAULT 1.0
#define WSF_FACTOR_MIN 0.05
#define WSF_FACTOR_MAX 5.0

enum wsf_factor_key {
	WSF_FACTOR_LEGACY,
	WSF_FACTOR_SCROLL_VERTICAL,
	WSF_FACTOR_SCROLL_HORIZONTAL,
	WSF_FACTOR_PINCH_ZOOM,
	WSF_FACTOR_PINCH_ROTATE,
	WSF_FACTOR_COUNT
};

struct wsf_config_values {
	double values[WSF_FACTOR_COUNT];
	bool present[WSF_FACTOR_COUNT];
};

enum wsf_factor_override {
	WSF_OVERRIDE_SCROLL_VERTICAL = 1 << 0,
	WSF_OVERRIDE_SCROLL_HORIZONTAL = 1 << 1,
	WSF_OVERRIDE_PINCH_ZOOM = 1 << 2,
	WSF_OVERRIDE_PINCH_ROTATE = 1 << 3,
};

struct wsf_effective_factors {
	double scroll_vertical;
	double scroll_horizontal;
	double pinch_zoom;
	double pinch_rotate;
	bool used_legacy_factor;
	bool has_scroll_preference;
	unsigned overrides;
};

enum wsf_config_status {
	WSF_CONFIG_OK = 0,
	WSF_CONFIG_MISSING = 1,
	WSF_CONFIG_INVALID = 2,
	WSF_CONFIG_ERROR = 3
};

bool wsf_debug_enabled(void);
const char *wsf_config_path(void);
void wsf_config_values_init(struct wsf_config_values *values);
int wsf_config_read(struct wsf_config_values *out_values, bool debug);
int wsf_effective_factors(struct wsf_effective_factors *out_factors, bool debug);
void wsf_override_factors(struct wsf_effective_factors *out_factors, bool debug);
int wsf_saved_factors(struct wsf_effective_factors *out_factors, bool debug);
bool wsf_parse_factor(const char *input, double *out_factor, bool allow_comment);
unsigned wsf_factor_override_mask(const char *name, const char *value);
int wsf_config_write_updates(const struct wsf_config_values *updates, bool debug);

#endif
