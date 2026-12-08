/*
 * Live-reload test for the GNOME preload.
 *
 *   usage: gnome-shell <libwsf_preload.so> <wsf>
 *
 * The binary is named gnome-shell so the preload activates in it, and it
 * links the fake libinput from fake-libinput.c. It creates a throwaway HOME
 * with a config, then runs itself again with LD_PRELOAD set to the built
 * preload: the preload reads HOME when it loads and removes itself from
 * LD_PRELOAD for child processes, so both have to be set before the process
 * starts.
 *
 * After a check of the factor read at startup, each case changes the config
 * and reads the scroll value 1.5 ms later, the next event on a real
 * touchpad, which must already use the new factor.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* LIBINPUT_EVENT_POINTER_SCROLL_FINGER */
#define SCROLL_FINGER 405

struct libinput_event {
	int type;
};

struct libinput_event_pointer {
	struct libinput_event base;
};

double libinput_event_pointer_get_scroll_value(struct libinput_event_pointer *event, int axis);

static struct libinput_event_pointer event = {{SCROLL_FINGER}};
static const char *wsf;
static char config_dir[PATH_MAX];
static char config[PATH_MAX + 16];
static const char *log_path;
static double last_event_ms;
static int failures;

static double now_ms(void) {
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static double scroll(void) {
	last_event_ms = now_ms();
	return libinput_event_pointer_get_scroll_value(&event, 0);
}

static void wsf_set(const char *factor) {
	char command[PATH_MAX + 64];

	snprintf(command, sizeof(command), "'%s' set --scroll-vertical %s >/dev/null 2>&1", wsf, factor);
	if (system(command) != 0) {
		printf("FAIL: %s failed\n", command);
		exit(1);
	}
}

static bool write_file(const char *path, const char *contents) {
	FILE *file = fopen(path, "w");
	bool ok;

	if (file == NULL) {
		printf("FAIL: cannot write %s: %s\n", path, strerror(errno));
		return false;
	}
	ok = fputs(contents, file) >= 0;
	if (fclose(file) != 0) {
		ok = false;
	}
	if (!ok) {
		printf("FAIL: cannot write %s: %s\n", path, strerror(errno));
	}
	return ok;
}

static long log_size(void) {
	fflush(stderr);
	return lseek(STDERR_FILENO, 0, SEEK_END);
}

/* Counts "reloaded factors" lines the preload logged to stderr since `from`, or -1 */
static int reloads_since(long from) {
	FILE *file;
	char line[512];
	int count = 0;

	fflush(stderr);
	file = fopen(log_path, "r");
	if (file == NULL) {
		return -1;
	}
	if (fseek(file, from, SEEK_SET) != 0) {
		fclose(file);
		return -1;
	}
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strstr(line, "reloaded factors") != NULL) {
			count++;
		}
	}
	fclose(file);
	return count;
}

/*
 * The preload also notices changes on a stat() of the config at most every
 * 250 ms. A case only shows the inotify path at work if its check comes
 * sooner than that after the previous event. With `no_reload_from` set (a
 * log offset), the config must also not have been re-read since then.
 */
static void expect(const char *name, double want, bool must_be_watch, long no_reload_from) {
	double elapsed;
	double got;
	int reloads = 0;

	usleep(1500);
	elapsed = now_ms() - last_event_ms;
	got = scroll();
	if (no_reload_from >= 0) {
		reloads = reloads_since(no_reload_from);
	}
	if (got < want - 1e-6 || got > want + 1e-6) {
		printf("FAIL: %s: scroll value %.2f, expected %.2f\n", name, got, want);
		failures++;
	} else if (must_be_watch && elapsed >= 200) {
		printf("FAIL: %s: %.0f ms since the last event, too slow to tell the watch from the stat() fallback\n",
			name, elapsed);
		failures++;
	} else if (reloads < 0) {
		printf("FAIL: %s: cannot read the preload log %s\n", name, log_path);
		failures++;
	} else if (reloads > 0) {
		printf("FAIL: %s: the config was re-read\n", name);
		failures++;
	} else {
		printf("ok: %s\n", name);
	}
}

static int run_cases(void) {
	char tmp[PATH_MAX + 32];
	long before;

	expect("config read at startup", 5.0, false, -1);

	scroll();
	wsf_set("2.0");
	expect("wsf set during a gesture", 20.0, true, -1);

	scroll();
	wsf_set("3.0");
	wsf_set("4.0");
	expect("two wsf set back to back", 40.0, true, -1);

	scroll();
	if (!write_file(config, "scroll_vertical_factor=0.25\n")) {
		return 1;
	}
	expect("in-place edit without rename", 2.5, true, -1);

	scroll();
	before = log_size();
	snprintf(tmp, sizeof(tmp), "%s/config.tmp.test", config_dir);
	if (!write_file(tmp, "scroll_vertical_factor=5.0\n")) {
		return 1;
	}
	unlink(tmp);
	expect("config.tmp file touched", 2.5, true, before);

	scroll();
	unlink(config);
	expect("config removed", 10.0, true, -1);

	if (rmdir(config_dir) != 0) {
		printf("FAIL: cannot remove %s: %s\n", config_dir, strerror(errno));
		return 1;
	}
	scroll();
	wsf_set("3.0");
	usleep(300 * 1000);
	expect("config dir removed and recreated (stat fallback)", 30.0, false, -1);

	scroll();
	wsf_set("1.5");
	expect("wsf set after the watch is re-armed", 15.0, true, -1);

	return failures ? 1 : 0;
}

static int run_child(const char *preload, char **argv) {
	char home[] = "/tmp/wsf-reload-test-XXXXXX";
	char dot_config[PATH_MAX];
	char log[PATH_MAX];
	char command[PATH_MAX + 16];
	char self[PATH_MAX];
	int status;
	int result = 1;
	pid_t pid;

	if (mkdtemp(home) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(dot_config, sizeof(dot_config), "%s/.config", home);
	snprintf(config_dir, sizeof(config_dir), "%s/.config/wayland-scroll-factor", home);
	if (mkdir(dot_config, 0700) != 0 || mkdir(config_dir, 0700) != 0) {
		perror("mkdir");
		goto cleanup;
	}
	snprintf(config, sizeof(config), "%s/config", config_dir);
	if (!write_file(config, "scroll_vertical_factor=0.5\n")) {
		goto cleanup;
	}
	snprintf(log, sizeof(log), "%s/preload.log", home);

	/* Started by its real path, so its process name stays gnome-shell */
	if (realpath("/proc/self/exe", self) == NULL) {
		perror("realpath");
		goto cleanup;
	}
	pid = fork();
	if (pid < 0) {
		perror("fork");
		goto cleanup;
	}
	if (pid == 0) {
		setenv("HOME", home, 1);
		setenv("LD_PRELOAD", preload, 1);
		setenv("WSF_DEBUG", "1", 1);
		unsetenv("WSF_TARGETS");
		setenv("WSF_RELOAD_TEST_LOG", log, 1);
		execv(self, argv);
		perror("execv");
		_exit(1);
	}
	if (waitpid(pid, &status, 0) < 0) {
		perror("waitpid");
	} else if (WIFEXITED(status)) {
		result = WEXITSTATUS(status);
	}

cleanup:
	snprintf(command, sizeof(command), "rm -rf '%s'", home);
	if (system(command) != 0) {
		fprintf(stderr, "could not remove %s\n", home);
	}
	return result;
}

int main(int argc, char **argv) {
	if (argc != 3) {
		fprintf(stderr, "usage: %s <libwsf_preload.so> <wsf>\n", argv[0]);
		return 1;
	}
	wsf = argv[2];
	log_path = getenv("WSF_RELOAD_TEST_LOG");
	if (log_path == NULL) {
		return run_child(argv[1], argv);
	}

	snprintf(config_dir, sizeof(config_dir), "%s/.config/wayland-scroll-factor", getenv("HOME"));
	snprintf(config, sizeof(config), "%s/config", config_dir);
	if (freopen(log_path, "a", stderr) == NULL) {
		perror("freopen");
		return 1;
	}
	return run_cases();
}
