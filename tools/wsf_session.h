#ifndef WSF_SESSION_H
#define WSF_SESSION_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

#define WSF_ENV_VALUE_MAX 32768

struct wsf_manager {
	bool readable;
	bool preload_present;
	const char *undecodable_key;
	char preload[WSF_ENV_VALUE_MAX];
	char config_home[PATH_MAX];
	char home[PATH_MAX];
};

struct wsf_session {
	struct wsf_manager manager;
	char path[PATH_MAX];
	bool present;
	bool file_error;
	bool configured;
	bool configured_matches;
	bool configured_other_preloads;
	bool legacy_configured;
};

void wsf_session_read(struct wsf_session *state, const char *library);
int wsf_session_change(const char *library, int count, char **removing,
	const char *uninstall_prefix);
bool wsf_library_path(char *buf, size_t size);

#endif
