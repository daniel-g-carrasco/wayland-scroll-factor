#define _GNU_SOURCE

#include "wsf_uninstall.h"
#include "wsf_file.h"
#include "wsf_ld_preload.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct target {
	char *path;
	int parent;
	int file;
	struct stat original;
};

struct wsf_removal {
	size_t count;
	struct target targets[];
};

#define DIR_FLAGS (O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)

/* Paths have already passed proper_child. Open each component relative to
 * its predecessor so a directory symlink can never redirect a lookup. */
static int open_parent(const char *path) {
	char part[NAME_MAX + 1];
	int dir = open("/", DIR_FLAGS);
	const char *start = path + 1;
	const char *slash;
	while (dir >= 0 && (slash = strchr(start, '/')) != NULL) {
		size_t length = (size_t) (slash - start);
		if (length > NAME_MAX) {
			close(dir);
			errno = ENAMETOOLONG;
			return -1;
		}
		memcpy(part, start, length);
		part[length] = '\0';
		int next = openat(dir, part, DIR_FLAGS);
		int error = errno;
		close(dir);
		errno = error;
		dir = next;
		start = slash + 1;
	}
	return dir;
}

void wsf_removal_free(struct wsf_removal *removal) {
	if (removal == NULL) {
		return;
	}
	for (size_t i = 0; i < removal->count; i++) {
		struct target *item = &removal->targets[i];
		if (item->file >= 0) {
			close(item->file);
		}
		if (item->parent >= 0) {
			close(item->parent);
		}
		free(item->path);
	}
	free(removal);
}

static bool remember(struct wsf_removal *removal, const char *path) {
	/* An explicit LIBDIR can also be one of the default locations. */
	for (size_t i = 0; i < removal->count; i++) {
		if (strcmp(removal->targets[i].path, path) == 0) {
			return true;
		}
	}
	struct target *item = &removal->targets[removal->count++];
	*item = (struct target) {.path = strdup(path), .parent = -1, .file = -1};
	if (item->path == NULL) {
		return false;
	}
	item->parent = open_parent(path);
	if (item->parent < 0) {
		return errno == ENOENT;
	}
	item->file = openat(item->parent, wsf_basename(path), O_PATH | O_NOFOLLOW | O_CLOEXEC);
	if (item->file < 0) {
		return errno == ENOENT;
	}
	if (fstat(item->file, &item->original) != 0) {
		return false;
	}
	if (!wsf_file_owned(&item->original)) {
		errno = EPERM;
		return false;
	}
	return faccessat(item->parent, ".", W_OK | X_OK, 0) == 0;
}

/* The open file and directory keep their inodes pinned during the manager
 * reload. Check the directory even if its file was missing. */
static bool parent_unchanged(const struct target *item) {
	int dir = open_parent(item->path);
	if (dir < 0) {
		return item->parent < 0 && errno == ENOENT;
	}
	struct stat parent, pinned;
	bool ok = item->parent >= 0 && fstat(dir, &parent) == 0 &&
		fstat(item->parent, &pinned) == 0 && wsf_same_inode(&parent, &pinned);
	close(dir);
	return ok;
}

static bool unchanged(const struct target *item) {
	if (!parent_unchanged(item)) {
		return false;
	}
	if (item->parent < 0) {
		return true;
	}
	struct stat current;
	if (fstatat(item->parent, wsf_basename(item->path), &current, AT_SYMLINK_NOFOLLOW) != 0) {
		return item->file < 0 && errno == ENOENT;
	}
	return item->file >= 0 && wsf_file_same_version(&current, &item->original);
}

/* Claim the entry atomically before inspecting the object we actually got.
 * Only unlink in our private directory. If someone replaced the entry, put
 * it back without overwriting a newer installation. */
static bool remove_target(const struct target *item) {
	unsigned long long nonce;
	if (getentropy(&nonce, sizeof(nonce)) != 0) {
		return false;
	}
	char tmp[48];
	snprintf(tmp, sizeof(tmp), ".wsf-remove-%016llx", nonce);
	int parent = item->parent;
	const char *name = wsf_basename(item->path);
	if (mkdirat(parent, tmp, 0700) != 0) {
		return false;
	}
	int stage = openat(parent, tmp, DIR_FLAGS);
	bool removed = false;
	struct stat st;
	if (stage < 0 || fstat(stage, &st) != 0) {
		goto done;
	}
	if (st.st_uid != geteuid() || (st.st_mode & 0077) != 0) {
		errno = EPERM;
		goto done;
	}
	if (renameat2(parent, name, stage, "item", RENAME_NOREPLACE) != 0) {
		goto done;
	}
	/* A rename changes ctime. Compare the pinned identity and file data
	 * timestamps instead, without following a substituted symlink. */
	const struct stat *original = &item->original;
	if (fstatat(stage, "item", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
		wsf_file_owned(&st) && wsf_same_inode(&st, original) &&
		st.st_size == original->st_size &&
		st.st_mtim.tv_sec == original->st_mtim.tv_sec &&
		st.st_mtim.tv_nsec == original->st_mtim.tv_nsec && parent_unchanged(item)) {
		removed = unlinkat(stage, "item", 0) == 0;
	} else {
		errno = EAGAIN;
	}
	if (!removed) {
		int error = errno;
		if (renameat2(stage, "item", parent, name, RENAME_NOREPLACE) != 0) {
			fprintf(stderr, "Kept the displaced file in %s/item beside %s.\n", tmp, item->path);
		}
		errno = error;
	}
done:
	{
		int error = errno;
		if (stage >= 0) {
			close(stage);
		}
		if (unlinkat(parent, tmp, AT_REMOVEDIR) != 0 && removed) {
			return false;
		}
		errno = error;
	}
	return removed;
}

bool wsf_removal_apply(const struct wsf_removal *removal) {
	for (size_t i = 0; i < removal->count; i++) {
		const struct target *item = &removal->targets[i];
		if (!unchanged(item)) {
			fprintf(stderr, "Cannot safely remove %s: installation changed.\n", item->path);
			return false;
		}
	}
	for (size_t i = 0; i < removal->count; i++) {
		const struct target *item = &removal->targets[i];
		if (item->file >= 0 && !remove_target(item)) {
			fprintf(stderr, "Cannot safely remove %s: %s\n", item->path, strerror(errno));
			return false;
		}
	}
	return true;
}


static bool proper_child(const char *parent, const char *path) {
	size_t length = strlen(parent);
	if (strncmp(path, parent, length) != 0 || path[length] != '/') {
		return false;
	}
	const char *part = path + length + 1;
	for (;;) {
		size_t len = strcspn(part, "/");
		if (len == 0 || (len == 1 && part[0] == '.') ||
			(len == 2 && part[0] == '.' && part[1] == '.')) {
			return false;
		}
		if (part[len] == '\0') {
			return true;
		}
		part += len + 1;
	}
}

struct wsf_removal *wsf_removal_prepare(const char *prefix, int count, char **libraries) {
	/* Remove the CLI last so an incomplete removal can be retried. */
	static const char *const installed[] = {
		"bin/wsf-gui", "bin/wsf-hyprland",
		"bin/wsf-session-wrapper", "bin/wsf-start-hyprland",
		"share/applications/io.github.danielgrasso.WaylandScrollFactor.desktop",
		"share/wayland-sessions/wayland-scroll-factor-hyprland.desktop",
		"share/wayland-scroll-factor/hyprland/wsf.lua",
		"share/metainfo/io.github.danielgrasso.WaylandScrollFactor.metainfo.xml",
		"share/icons/hicolor/scalable/apps/io.github.danielgrasso.WaylandScrollFactor.svg",
		"share/icons/hicolor/128x128/apps/io.github.danielgrasso.WaylandScrollFactor.png",
		"share/icons/hicolor/256x256/apps/io.github.danielgrasso.WaylandScrollFactor.png",
		"share/icons/hicolor/512x512/apps/io.github.danielgrasso.WaylandScrollFactor.png",
		"bin/wsf",
	};
	char home[PATH_MAX];
	const char *user_home = getenv("HOME");
	if (geteuid() == 0 || !user_home || !realpath(user_home, home) || !proper_child(home, prefix)) {
		fprintf(stderr, "User removal requires a prefix inside your own HOME.\n");
		return NULL;
	}
	size_t total = (size_t) count + sizeof(installed) / sizeof(*installed);
	if (count < 0 || total > (SIZE_MAX - sizeof(struct wsf_removal)) / sizeof(struct target)) {
		fprintf(stderr, "Too many installation paths.\n");
		return NULL;
	}
	struct wsf_removal *removal = calloc(1, sizeof(*removal) + total * sizeof(struct target));
	if (removal == NULL) {
		perror("Cannot prepare removal");
		return NULL;
	}
	for (size_t i = 0; i < total; i++) {
		char joined[PATH_MAX];
		const char *path;
		if (i < (size_t) count) {
			path = libraries[i];
		} else {
			int len = snprintf(joined, sizeof(joined), "%s/%s", prefix, installed[i - (size_t) count]);
			if (len < 0 || len >= PATH_MAX) {
				fprintf(stderr, "Installation path is too long.\n");
				goto fail;
			}
			path = joined;
		}
		if (!proper_child(prefix, path) || strlen(path) >= PATH_MAX) {
			fprintf(stderr, "Cannot safely remove %s: invalid path.\n", path);
			goto fail;
		}
		if (!remember(removal, path)) {
			fprintf(stderr, "Cannot safely remove %s: %s\n", path, strerror(errno));
			goto fail;
		}
	}
	return removal;

fail:
	wsf_removal_free(removal);
	return NULL;
}
