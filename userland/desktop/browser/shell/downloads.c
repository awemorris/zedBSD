/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The downloads of the window mode: the folder they are saved in (Downloads
 * in the user's home), what the engine's instance says of them, and the
 * folder shown in Files.
 *
 * The engine saves each on a thread of its own, which wakes the window's
 * thread (shell_downloads_wake).  The main loop then reads the list
 * (shell_downloads_round), keeps the newest of it, counts those still going
 * and writes a line for each change of state.  Names and URLs go into no
 * line.
 */

#include "shell/internal.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/stat.h>
#endif

/* The folder's name in the user's home, the program that shows it, and the home it is under. */
#if defined(_WIN32)
#define DOWNLOADS_NAME		"\\Downloads"
#define DOWNLOADS_PROGRAM	"explorer.exe"
#else
#define DOWNLOADS_NAME		"/Downloads"
#define DOWNLOADS_PROGRAM	KEILAND_BINDIR "/files"
#endif

/* What one reading of the engine's list gathers: the newest downloads, and how many of all of them still go. */
struct downloads_reading {
	struct shell_download items[SHELL_DOWNLOADS_KEPT];
	unsigned count;
	unsigned going;
};

static void downloads_copy(void *context, const struct browser_download *download);
static int downloads_changed(const struct shell_downloads *downloads, const struct downloads_reading *reading);
static const struct shell_download *downloads_find(const struct shell_downloads *downloads, uint64_t id);
static void downloads_news(struct shell_downloads *downloads, const struct shell_download *before, const struct shell_download *now);
static void downloads_line(const struct shell_download *download);
static const char *downloads_state_word(enum browser_download_state state);
static int downloads_home(char *home, size_t size);
static int downloads_make(const char *folder);

/*
 * Writes the folder downloads are saved in: Downloads in the user's home.
 *
 * Returns 0, or ENOENT without a home, or ENAMETOOLONG (the folder is then
 * the empty string).
 */
int
shell_downloads_folder(
	char *folder,
	size_t size)
{
	char home[SHELL_DIRECTORY_MAX];
	int written;
	int error;

	/* Nothing is written yet. */
	folder[0] = '\0';

	/* The user's home. */
	error = downloads_home(home, sizeof(home));
	if (error != 0)
		return error;

	/* The folder in it. */
	written = snprintf(folder, size, "%s%s", home, DOWNLOADS_NAME);
	if (written < 0 || (size_t)written >= size) {
		folder[0] = '\0';
		return ENAMETOOLONG;
	}

	/* Succeeded: the folder. */
	return 0;
}

/*
 * The instance's download_wake, on the engine's thread: notes that there is
 * news and wakes the window's thread.
 */
void
shell_downloads_wake(
	void *context)
{
	struct shell_downloads *downloads;

	/* The news, then the wake the program's loop hears. */
	downloads = context;
	portable_atomic_store(&downloads->woken, 1, PORTABLE_RELEASE);
	downloads->poke(downloads->poke_context);
}

/*
 * Reads the engine's list when it has news: keeps the newest downloads,
 * counts those still going and writes a line for each whose state changed.
 *
 * Returns 1 when anything kept changed, else 0.
 */
int
shell_downloads_round(
	struct shell_downloads *downloads)
{
	struct downloads_reading reading;
	const struct shell_download *before;
	unsigned index;
	int changed;
	int news;
	int error;

	/* Nothing new (the mark is taken first, so that news arriving during the read is read next time). */
	news = portable_atomic_exchange(&downloads->woken, 0, PORTABLE_ACQ_REL);
	if (!news || downloads->instance == NULL)
		return 0;

	/* The list as it is now. */
	memset(&reading, 0, sizeof(reading));
	error = browser_downloads_read(downloads->instance, downloads_copy, &reading);
	if (error != 0) {
		printf("ZBROWSER ERROR downloads-read error=%d\n", error);
		fflush(stdout);
		return 0;
	}

	/* A line for each download that is new or in another state, and the card's news. */
	for (index = 0U; index < reading.count; index++) {
		before = downloads_find(downloads, reading.items[index].id);
		if (before == NULL || before->state != reading.items[index].state)
			downloads_line(&reading.items[index]);
		downloads_news(downloads, before, &reading.items[index]);
	}

	/* The highest id read; the engine numbers them in order. */
	for (index = 0U; index < reading.count; index++) {
		if (reading.items[index].id > downloads->newest)
			downloads->newest = reading.items[index].id;
	}

	/* What was kept is replaced. */
	changed = downloads_changed(downloads, &reading);
	memcpy(downloads->items, reading.items, sizeof(downloads->items));
	downloads->count = reading.count;
	downloads->going = reading.going;
	if (changed)
		downloads->serial++;

	/* Succeeded: whether the list changed. */
	return changed;
}

/*
 * Shows the downloads' folder in Files (the system's file manager on
 * Windows), made first when it is not there.  from is the window it was
 * asked in.
 *
 * Returns 0, or ENOENT without a folder, or the error of making it or of
 * starting the program.
 */
int
shell_downloads_show(
	struct shell_downloads *downloads,
	struct kl_app *app,
	struct kl_window *from)
{
	struct kl_launch_options options;
	const char *arguments[3];
	int error;

	/* Without a folder there is nothing to show. */
	if (downloads->folder[0] == '\0')
		return ENOENT;

	/* The folder, which may not be there before the first download. */
	error = downloads_make(downloads->folder);
	if (error != 0)
		return error;

	/* The program that shows it. */
	arguments[0] = DOWNLOADS_PROGRAM;
	arguments[1] = downloads->folder;
	arguments[2] = NULL;
	memset(&options, 0, sizeof(options));
	options.argv = arguments;
	options.from = from;
	error = kl_launch(app, &options);
	if (error != 0)
		return error;

	/* Succeeded: the folder is shown. */
	return 0;
}

/* Copies one download of the list, and counts it when it is still going. */
static void
downloads_copy(
	void *context,
	const struct browser_download *download)
{
	struct downloads_reading *reading;
	struct shell_download *item;

	/* Every one still going counts, kept or not. */
	reading = context;
	if (download->state == BROWSER_DOWNLOAD_GOING)
		reading->going++;

	/* The newest are kept. */
	if (reading->count == SHELL_DOWNLOADS_KEPT)
		return;
	item = &reading->items[reading->count];
	reading->count++;
	item->id = download->id;
	item->state = download->state;
	item->received = download->received;
	item->total = download->total;
	item->error = download->error;
	(void)snprintf(item->name, sizeof(item->name), "%s", download->name);
	(void)snprintf(item->origin, sizeof(item->origin), "%s", download->origin);
}

/* Tells whether a reading differs from what is kept, in the list or in how far its downloads came. */
static int
downloads_changed(
	const struct shell_downloads *downloads,
	const struct downloads_reading *reading)
{
	const struct shell_download *old;
	const struct shell_download *now;
	unsigned index;

	/* Another number of them, or of those going. */
	if (reading->count != downloads->count || reading->going != downloads->going)
		return 1;

	/* Each in its place. */
	for (index = 0U; index < reading->count; index++) {
		old = &downloads->items[index];
		now = &reading->items[index];
		if (old->id != now->id || old->state != now->state || old->received != now->received || old->total != now->total)
			return 1;
	}

	/* Succeeded: nothing changed. */
	return 0;
}

/* Finds a download kept by its id (NULL: none). */
static const struct shell_download *
downloads_find(
	const struct shell_downloads *downloads,
	uint64_t id)
{
	unsigned index;

	/* Each in turn. */
	for (index = 0U; index < downloads->count; index++) {
		if (downloads->items[index].id == id)
			return &downloads->items[index];
	}

	/* Not kept. */
	return NULL;
}

/*
 * Notes the card's news of a download: one that began (its id was not read
 * before and it was not canceled), or one that ended well or badly.
 */
static void
downloads_news(
	struct shell_downloads *downloads,
	const struct shell_download *before,
	const struct shell_download *now)
{
	/* A new one; an older one that comes back into the list's newest is not. */
	if (before == NULL) {
		if (now->id > downloads->newest && now->state != BROWSER_DOWNLOAD_CANCELED)
			downloads->started = 1;
		return;
	}

	/* One that was going and ended. */
	if (before->state != BROWSER_DOWNLOAD_GOING)
		return;
	if (now->state == BROWSER_DOWNLOAD_DONE || now->state == BROWSER_DOWNLOAD_FAILED)
		downloads->finished = 1;
}

/* Writes the line the tests read of a download's state (not its name or URL). */
static void
downloads_line(
	const struct shell_download *download)
{
	const char *word;

	/* The state, how far it came and why it failed. */
	word = downloads_state_word(download->state);
	printf("ZBROWSER DOWNLOAD id=%llu state=%s bytes=%llu total=%llu error=%d\n", (unsigned long long)download->id, word,
	    (unsigned long long)download->received, (unsigned long long)download->total, download->error);
	fflush(stdout);
}

/* Gives the word the lines use for a state. */
static const char *
downloads_state_word(
	enum browser_download_state state)
{
	/* Each state's word. */
	switch (state) {
	case BROWSER_DOWNLOAD_GOING:
		return "going";
	case BROWSER_DOWNLOAD_DONE:
		return "done";
	case BROWSER_DOWNLOAD_FAILED:
		return "failed";
	default:
		break;
	}

	/* Succeeded: the one left. */
	return "canceled";
}

#if defined(_WIN32)

/* Writes the user's home (%USERPROFILE%) in UTF-8; 0, ENOENT or ENAMETOOLONG. */
static int
downloads_home(
	char *home,
	size_t size)
{
	const wchar_t *wide;
	int written;

	/* The variable Windows keeps the home in. */
	wide = _wgetenv(L"USERPROFILE");
	if (wide == NULL || wide[0] == L'\0')
		return ENOENT;

	/* In UTF-8, as the rest of the program reads paths. */
	written = WideCharToMultiByte(CP_UTF8, 0, wide, -1, home, (int)size, NULL, NULL);
	if (written <= 0)
		return ENAMETOOLONG;

	/* Succeeded: the home. */
	return 0;
}

/* Makes the folder unless it is there; 0, EILSEQ or EIO. */
static int
downloads_make(
	const char *folder)
{
	WCHAR wide[SHELL_DIRECTORY_MAX];
	DWORD code;
	BOOL made;
	int length;

	/* The path as Windows takes it. */
	length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, folder, -1, wide, SHELL_DIRECTORY_MAX);
	if (length == 0)
		return EILSEQ;

	/* Made, or there already. */
	made = CreateDirectoryW(wide, NULL);
	if (made)
		return 0;
	code = GetLastError();
	if (code != ERROR_ALREADY_EXISTS)
		return EIO;

	/* Succeeded: it was there. */
	return 0;
}

#else

/* Writes the user's home ($HOME); 0, ENOENT or ENAMETOOLONG. */
static int
downloads_home(
	char *home,
	size_t size)
{
	const char *given;
	int written;

	/* The variable the system keeps the home in. */
	given = getenv("HOME");
	if (given == NULL || given[0] == '\0')
		return ENOENT;

	/* Copied whole or not at all. */
	written = snprintf(home, size, "%s", given);
	if (written < 0 || (size_t)written >= size)
		return ENAMETOOLONG;

	/* Succeeded: the home. */
	return 0;
}

/* Makes the folder unless it is there, for the user alone; 0 or an errno value. */
static int
downloads_make(
	const char *folder)
{
	int failed;

	/* Made, or there already. */
	failed = mkdir(folder, 0700);
	if (failed != 0 && errno != EEXIST)
		return errno;

	/* Succeeded: the folder is there. */
	return 0;
}

#endif
