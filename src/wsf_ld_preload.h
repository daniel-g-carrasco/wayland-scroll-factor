#ifndef WSF_LD_PRELOAD_H
#define WSF_LD_PRELOAD_H

#include <stdbool.h>
#include <stddef.h>

#define WSF_PRELOAD_NAME "libwsf_preload.so"

const char *wsf_basename(const char *path);
bool wsf_paths_equivalent(const char *left, const char *right);
bool wsf_preload_is_wsf(const char *entry, const char *library);
bool wsf_preload_next(const char **cursor, char *entry, size_t size);
bool wsf_preload_contains(const char *list, const char *library);
bool wsf_preload_append(char *buf, size_t size, const char *entry);
/* A filter callback returns 1 to remove, 0 to keep, or -1 on error. */
typedef int (*wsf_preload_match_fn)(const char *entry, const void *context);
bool wsf_preload_filter_by(const char *list, wsf_preload_match_fn match, const void *context,
	char *out, size_t size, unsigned *removed);
bool wsf_preload_filter(const char *list, const char *library,
	char *out, size_t size, unsigned *removed);
bool wsf_preload_path_valid(const char *path);

#endif
