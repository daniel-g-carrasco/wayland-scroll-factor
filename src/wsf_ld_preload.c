#define _GNU_SOURCE

#include "wsf_ld_preload.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

const char *wsf_basename(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash == NULL ? path : slash + 1;
}

bool wsf_paths_equivalent(const char *left, const char *right) {
	if (left == NULL || right == NULL) {
		return false;
	}
	if (strcmp(left, right) == 0) {
		return true;
	}
	if (*left != '/' || *right != '/') {
		return false;
	}
	char left_real[PATH_MAX];
	char right_real[PATH_MAX];
	return realpath(left, left_real) != NULL && realpath(right, right_real) != NULL &&
		strcmp(left_real, right_real) == 0;
}

bool wsf_preload_is_wsf(const char *entry, const char *library) {
	if (strcmp(wsf_basename(entry), WSF_PRELOAD_NAME) == 0) {
		return true;
	}
	if (*entry != '/') {
		return false;
	}
	if (library != NULL && strcmp(entry, library) == 0) {
		return true;
	}
	char resolved[PATH_MAX];
	return realpath(entry, resolved) != NULL &&
		(strcmp(wsf_basename(resolved), WSF_PRELOAD_NAME) == 0 ||
		 wsf_paths_equivalent(resolved, library));
}

bool wsf_preload_next(const char **cursor, char *entry, size_t size) {
	const char *start = *cursor;
	while (*start == ':' || isspace((unsigned char) *start)) {
		start++;
	}
	const char *end = start;
	while (*end != '\0' && *end != ':' && !isspace((unsigned char) *end)) {
		end++;
	}
	*cursor = end;
	size_t len = (size_t) (end - start);
	if (len >= size) {
		errno = E2BIG;
		return false;
	}
	memcpy(entry, start, len);
	entry[len] = '\0';
	return true;
}

bool wsf_preload_contains(const char *list, const char *library) {
	char entry[PATH_MAX];
	while (*list != '\0') {
		if (wsf_preload_next(&list, entry, sizeof(entry)) && *entry != '\0' &&
			(library != NULL ? wsf_paths_equivalent(entry, library) :
				wsf_preload_is_wsf(entry, NULL))) {
			return true;
		}
	}
	return false;
}

bool wsf_preload_append(char *buf, size_t size, const char *entry) {
	size_t used = strlen(buf);
	size_t len = strlen(entry);
	if (len == 0) {
		return true;
	}
	size_t separator = used > 0;
	if (used + separator + len >= size) {
		errno = E2BIG;
		return false;
	}
	if (separator) {
		buf[used++] = ':';
	}
	memcpy(buf + used, entry, len + 1);
	return true;
}

bool wsf_preload_filter_by(const char *list, wsf_preload_match_fn match, const void *context,
	char *out, size_t size, unsigned *removed) {
	char entry[PATH_MAX];
	*removed = 0;
	*out = '\0';
	while (*list != '\0') {
		if (!wsf_preload_next(&list, entry, sizeof(entry))) {
			return false;
		}
		int selected = *entry == '\0' ? 0 : match(entry, context);
		if (selected < 0) {
			return false;
		}
		if (selected > 0) {
			(*removed)++;
		} else if (!wsf_preload_append(out, size, entry)) {
			return false;
		}
	}
	return true;
}

static int match_wsf(const char *entry, const void *library) {
	return wsf_preload_is_wsf(entry, library);
}

bool wsf_preload_filter(const char *list, const char *library,
	char *out, size_t size, unsigned *removed) {
	return wsf_preload_filter_by(list, match_wsf, library, out, size, removed);
}

bool wsf_preload_path_valid(const char *path) {
	if (*path != '/') {
		return false;
	}
	for (; *path != '\0'; path++) {
		unsigned char c = (unsigned char) *path;
		if (isspace(c) || iscntrl(c) || strchr(":\\'\"$`", c) != NULL) {
			return false;
		}
	}
	return true;
}
