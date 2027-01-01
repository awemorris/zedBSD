/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the names dropped on the file manager's window
 * (userland/desktop/files/dnd.c and task.c, unchanged).  A folder's URI may
 * end in slashes, which are not part of its name; a path without a name of
 * its own (the root, "." or "..") never counts as an item in the
 * destination's way, since what it would replace is the destination itself.
 * Nothing is moved: only the parser and the collision question are asked.
 * The log line of a dropped list has its length only when KL_LOG_TEXT is 1.
 * A dropped picture is a new file of the folder, never over one that is there.
 */

#include "userland/desktop/files/dnd.c"

#include "userland/desktop/files/ops.h"

#include <limits.h>
#include <stdarg.h>

static int failures;

/* The last line of the log, and the list or the picture the window gives (NULL for none). */
static char last_line[256];
static const char *dropped_list;
static const char *dropped_picture;

static void check_path(const char *uri, const char *expected);
static void check_dropped(const char *uri);
static void check_own_host(void);
static void check_free(const char *source, const char *destination);
static void check_log(const char *value, const char *expected);
static void check_picture(const char *folder, const char *data, const char *name);

/* The log and the window calls dnd.c names; only the reading of a drop is reached here. */
void
fm_log(
	const char *format,
	...)
{
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(last_line, sizeof(last_line), format, arguments);
	va_end(arguments);
}

const char *
kl_tr(
	const char *text)
{
	return text;
}

int
kl_window_start_drag_icon(
	struct kl_window *window,
	const struct kl_drag_data *data,
	size_t count,
	uint32_t actions,
	uint32_t serial,
	const struct kl_drag_icon *icon)
{
	(void)icon;
	(void)window;
	(void)data;
	(void)count;
	(void)actions;
	(void)serial;
	return ENOTSUP;
}

void
kl_window_answer_drop(
	struct kl_window *window,
	uint32_t actions,
	uint32_t preferred)
{
	(void)window;
	(void)actions;
	(void)preferred;
}

int
kl_window_receive_drop(
	struct kl_window *window,
	char **data,
	size_t *length,
	unsigned *type)
{
	(void)window;
	if (dropped_picture != NULL) {
		*data = strdup(dropped_picture);
		if (*data == NULL)
			return ENOMEM;
		*length = strlen(dropped_picture);
		*type = KL_DROP_IMAGE;
		return 0;
	}
	if (dropped_list == NULL)
		return ENOTSUP;
	*data = strdup(dropped_list);
	if (*data == NULL)
		return ENOMEM;
	*length = strlen(dropped_list);
	*type = KL_DROP_URIS;
	return 0;
}

void
kl_window_finish_drop(
	struct kl_window *window,
	uint32_t action)
{
	(void)window;
	(void)action;
}

/* Checks the parser and the question; the last line is PASS or FAIL. */
int
main(void)
{
	char folder[] = "/build/tmp/files-drop-XXXXXX";
	char made[PATH_MAX];
	char *top;

	/* The slashes at the end go, however they are written. */
	check_path("file:///a/dir", "/a/dir");
	check_path("file:///a/dir/", "/a/dir");
	check_path("file:///a/dir///\r\n", "/a/dir");
	check_path("file://localhost/a/dir", "/a/dir");
	check_path("file://LocalHost/a/dir", "/a/dir");
	check_own_host();

	/* A line naming something else than it reads as is left out. */
	check_dropped("file:///a/dir/%00x\r\n");
	check_dropped("file:///a/dir%2F\r\n");
	check_dropped("file:///a%2fdir");
	check_dropped("file://otherhost.invalid/a/dir\r\n");
	check_path("file:///a/b%20/", "/a/b ");
	check_path("file:///", "/");
	check_path("file:////", "/");

	/* Without a name of its own a path is in nobody's way. */
	check_free("/etc/", "/usr");
	check_free("/etc/.", "/usr");
	check_free("/etc/..", "/usr");
	check_free("/", "/usr");

	/* The length of what was dropped stays out of the log unless it is asked for. */
	check_log(NULL, "DND receive items=1");
	check_log("0", "DND receive items=1");
	check_log("1", "DND receive bytes=13 items=1");

	/* Pictures, each a file of its own. */
	top = getcwd(NULL, 0U);
	if (top == NULL)
		return 1;
	snprintf(made, sizeof(made), "%s%s", top, folder);
	free(top);
	if (mkdtemp(made) == NULL) {
		printf("FAIL no folder: %d\n", errno);
		return 1;
	}
	check_picture(made, "first", "Image.png");
	check_picture(made, "second", "Image 2.png");
	check_picture(made, "third", "Image 3.png");

	/* Tells how it went. */
	if (failures != 0) {
		printf("FAIL %d\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/* Checks the log line of a dropped list with a value of KL_LOG_TEXT (NULL for none). */
static void
check_log(
	const char *value,
	const char *expected)
{
	struct fm_window window;
	char **paths;
	size_t count;
	int error;
	int differs;

	/* The environment. */
	if (value == NULL)
		(void)unsetenv("KL_LOG_TEXT");
	else
		(void)setenv("KL_LOG_TEXT", value, 1);

	/* The drop. */
	memset(&window, 0, sizeof(window));
	last_line[0] = '\0';
	dropped_list = "file:///a/dir";
	error = fm_dnd_receive(&window, &paths, &count);
	dropped_list = NULL;
	if (error != 0) {
		printf("FAIL the list is not read: %d\n", error);
		failures++;
		return;
	}
	fm_paths_free(paths, count);

	/* Its line. */
	differs = strcmp(last_line, expected);
	if (differs != 0) {
		printf("FAIL the log has \"%s\", not \"%s\"\n", last_line, expected);
		failures++;
	}
}

/* Checks the file a dropped picture becomes: its name in the folder, and what it holds. */
static void
check_picture(
	const char *folder,
	const char *data,
	const char *name)
{
	struct fm_window window;
	char path[PATH_MAX];
	char expected[PATH_MAX];
	char held[64];
	FILE *file;
	size_t length;
	int differs;
	int error;

	/* The drop. */
	memset(&window, 0, sizeof(window));
	dropped_picture = data;
	error = fm_dnd_receive_content(&window, folder, path, sizeof(path));
	dropped_picture = NULL;

	/* Its name. */
	(void)snprintf(expected, sizeof(expected), "%s/%s", folder, name);
	differs = strcmp(path, expected);
	if (error != 0 || differs != 0) {
		printf("picture: error %d, \"%s\", not \"%s\"\n", error, path, expected);
		failures++;
		return;
	}

	/* What it holds. */
	length = 0U;
	file = fopen(path, "rb");
	if (file != NULL) {
		length = fread(held, 1U, sizeof(held), file);
		(void)fclose(file);
	}
	differs = 1;
	if (length == strlen(data))
		differs = memcmp(held, data, length);
	if (differs != 0) {
		printf("picture: %s does not hold what was dropped\n", name);
		failures++;
	}
}

/* Checks the one path a URI is read as. */
static void
check_path(
	const char *uri,
	const char *expected)
{
	char **paths;
	size_t count;
	int differs;
	int error;

	/* The list of one line. */
	paths = NULL;
	count = 0;
	error = dnd_parse(uri, strlen(uri), &paths, &count);
	differs = 1;
	if (error == 0 && count == 1U)
		differs = strcmp(paths[0], expected);
	if (differs != 0) {
		printf("path of %s: not %s\n", uri, expected);
		failures++;
	}

	/* The paths go. */
	fm_paths_free(paths, count);
}

/* Checks that a URI gives no path. */
static void
check_dropped(
	const char *uri)
{
	char **paths;
	size_t count;
	int error;

	/* The list of one line. */
	paths = NULL;
	count = 0;
	error = dnd_parse(uri, strlen(uri), &paths, &count);
	if (error != 0 || count != 0U) {
		printf("path of %s: not dropped\n", uri);
		failures++;
	}

	/* The paths go. */
	fm_paths_free(paths, count);
}

/* A URI with the machine's own name is this machine's. */
static void
check_own_host(void)
{
	char name[256];
	char uri[320];
	int status;

	/* Only a machine with a name. */
	status = gethostname(name, sizeof(name));
	if (status != 0 || name[0] == '\0')
		return;
	name[sizeof(name) - 1U] = '\0';
	snprintf(uri, sizeof(uri), "file://%s/a/dir", name);
	check_path(uri, "/a/dir");
}

/* Checks that a source does not collide with anything in a destination that is there. */
static void
check_free(
	const char *source,
	const char *destination)
{
	struct fm_task *task;
	char *sources[1];
	int collides;

	/* The question alone; the task is never stepped. */
	sources[0] = (char *)source;
	task = fm_task_new(FM_TASK_MOVE, sources, 1U, destination);
	collides = 1;
	if (task != NULL)
		collides = fm_task_collides(task, 0U);
	if (collides != 0) {
		printf("%s collides in %s\n", source, destination);
		failures++;
	}

	/* The task goes. */
	fm_task_free(task);
}
