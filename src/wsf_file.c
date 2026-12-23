#define _GNU_SOURCE

#include "wsf_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#define WSF_FILE_LIMIT (64 * 1024)

bool wsf_file_owned(const struct stat *st) {
	return S_ISREG(st->st_mode) && st->st_uid == geteuid() && st->st_nlink == 1;
}

bool wsf_same_inode(const struct stat *a, const struct stat *b) {
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

bool wsf_file_same_version(const struct stat *current, const struct stat *original) {
	return wsf_file_owned(current) && wsf_same_inode(current, original) &&
		current->st_size == original->st_size &&
		current->st_ctim.tv_sec == original->st_ctim.tv_sec &&
		current->st_ctim.tv_nsec == original->st_ctim.tv_nsec;
}

bool wsf_file_ensure_dir(const char *path) {
	if (mkdir(path, 0700) == 0) {
		return true;
	}
	if (errno != EEXIST) {
		return false;
	}
	struct stat st;
	if (lstat(path, &st) < 0) {
		return false;
	}
	if (!S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
		errno = EPERM;
		return false;
	}
	return true;
}

int wsf_file_lock(const char *path) {
	struct stat st;
	int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
	if (fd < 0) {
		return -1;
	}
	if (fstat(fd, &st) == 0) {
		if (!wsf_file_owned(&st)) {
			errno = EPERM;
		} else if (flock(fd, LOCK_EX) == 0) {
			return fd;
		}
	}
	int error = errno;
	close(fd);
	errno = error;
	return -1;
}

bool wsf_file_read(const char *path, struct wsf_file *file, bool writable) {
	*file = (struct wsf_file) {0};
	int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
	int fd = open(path, flags | (writable ? O_NOFOLLOW : 0));
	if (fd < 0) {
		return errno == ENOENT && lstat(path, &file->original) < 0 && errno == ENOENT;
	}

	bool ok = false;
	if (fstat(fd, &file->original) < 0) {
		goto done;
	}
	if (!S_ISREG(file->original.st_mode) ||
		(writable && !wsf_file_owned(&file->original))) {
		errno = EPERM;
		goto done;
	}
	if (file->original.st_size > WSF_FILE_LIMIT) {
		errno = EFBIG;
		goto done;
	}

	/* One extra byte detects growth while an external editor is writing. */
	size_t expected = (size_t) file->original.st_size;
	size_t capacity = expected + 1;
	file->data = malloc(capacity);
	if (file->data == NULL) {
		goto done;
	}
	while (file->size < capacity) {
		ssize_t n = read(fd, file->data + file->size, capacity - file->size);
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0) {
			goto done;
		}
		if (n == 0) {
			break;
		}
		file->size += (size_t) n;
	}
	if (file->size != expected || memchr(file->data, '\0', file->size) != NULL) {
		errno = file->size != expected ? EAGAIN : EINVAL;
		goto done;
	}
	file->data[file->size] = '\0';
	file->present = true;
	ok = true;

done:
	if (!ok) {
		free(file->data);
		file->data = NULL;
	}
	int error = errno;
	close(fd);
	errno = error;
	return ok;
}

static bool wsf_file_unchanged(const char *path, const struct wsf_file *file) {
	struct stat st;
	if (lstat(path, &st) < 0) {
		return !file->present && errno == ENOENT;
	}
	if (file->present && wsf_file_same_version(&st, &file->original)) {
		return true;
	}
	errno = EAGAIN;
	return false;
}

bool wsf_file_archive(const char *path, const struct wsf_file *original) {
	char *backup = NULL;
	if (asprintf(&backup, "%s.disabled.XXXXXX", path) < 0) {
		return false;
	}
	int fd = mkstemp(backup);
	if (fd < 0) {
		free(backup);
		return false;
	}
	close(fd);

	bool ok = wsf_file_unchanged(path, original) && rename(path, backup) == 0;
	int error = errno;
	if (ok) {
		printf("Kept the original environment file at %s\n", backup);
	} else {
		unlink(backup);
	}
	free(backup);
	errno = error;
	return ok;
}

bool wsf_file_replace(const char *path, const struct wsf_file *original,
	const char *data, size_t size) {
	if (size > WSF_FILE_LIMIT) {
		errno = EFBIG;
		return false;
	}
	if (data == NULL) {
		return wsf_file_unchanged(path, original) && unlink(path) == 0;
	}

	char *tmp = NULL;
	if (asprintf(&tmp, "%s.tmp.XXXXXX", path) < 0) {
		return false;
	}
	int fd = mkstemp(tmp);
	if (fd < 0) {
		free(tmp);
		return false;
	}

	FILE *stream = fdopen(fd, "w");
	bool ok = false;
	int error = errno;
	if (stream != NULL) {
		ok = fwrite(data, 1, size, stream) == size && fflush(stream) == 0 &&
			(!original->present || fchmod(fd, original->original.st_mode & 0777) == 0) &&
			fsync(fd) == 0;
		error = errno;
		if (fclose(stream) != 0 && ok) {
			ok = false;
			error = errno;
		}
	} else {
		close(fd);
	}

	if (ok) {
		ok = wsf_file_unchanged(path, original) && rename(tmp, path) == 0;
		error = errno;
	}
	if (!ok) {
		unlink(tmp);
	}
	free(tmp);
	errno = error;
	return ok;
}
