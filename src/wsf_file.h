#ifndef WSF_FILE_H
#define WSF_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>

struct wsf_file {
	char *data;
	size_t size;
	struct stat original;
	bool present;
};

bool wsf_file_ensure_dir(const char *path);
bool wsf_file_owned(const struct stat *st);
bool wsf_same_inode(const struct stat *a, const struct stat *b);
bool wsf_file_same_version(const struct stat *current, const struct stat *original);

/* Writers hold the returned lock until all dependent operations finish. */
int wsf_file_lock(const char *path);
bool wsf_file_read(const char *path, struct wsf_file *file, bool writable);
bool wsf_file_archive(const char *path, const struct wsf_file *original);
bool wsf_file_replace(const char *path, const struct wsf_file *original,
	const char *data, size_t size);

#endif
