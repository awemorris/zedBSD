/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A host test of the Browser App's requests for files
 * (userland/desktop/browser/shell/files.c) with stand-ins for libkeiland's
 * file chooser, its translations and the view's answer: a chosen path is
 * answered from the main loop and its folder starts the next chooser; the
 * request's extensions make two filters; a folder is chosen as a folder; a
 * cancel, a chooser that cannot open, a tab not in front and a second request
 * answer with nothing; and a page left, a tab switched or a tab closed closes
 * the chooser, with or without an answer.  The leak check of ASan finds a
 * path not let go.
 *
 * Run it with browser-shell-files-host-test.sh.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A chooser the stand-in opened: what it was told to start with, and whether it was let go. */
struct fake_chooser {
	struct kl_file_chooser_options options;
	char title[64];
	char application[64];
	char folder[256];
	char labels[2][64];
	char extensions[2][64];
	const struct kl_file_chooser_listener *listener;
	void *data;
	int destroyed;
};

/* What the last answer to the view was. */
struct fake_answer {
	struct browser_view *view;
	uint64_t id;
	size_t count;
	char path[256];
};

static struct fake_chooser fake_choosers[32];
static int fake_opened;
static int fake_destroyed;
static int fake_fails;
static int fake_translates;
static struct fake_answer fake_last;
static int fake_answers;

/* Set while an answer is to ask for another chooser from inside itself. */
static struct shell_files *fake_again;

static struct wl_display *const fake_display = (struct wl_display *)&fake_opened;
static struct xdg_toplevel *const fake_parent = (struct xdg_toplevel *)&fake_destroyed;
static struct browser_view *const fake_view = (struct browser_view *)&fake_last;
static struct browser_view *const fake_other_view = (struct browser_view *)&fake_answers;

static int checks;
static int failures;

static void check(int good, const char *what);
static void reset(struct shell_files *files);
static void ask(struct shell_files *files, struct xdg_toplevel *parent, struct browser_view *view, uint64_t id, enum browser_file_operation operation, const char *extensions);
static void done(struct shell_files *files, unsigned result, const char *path);
static void answered(const char *what, int answers, uint64_t id, const char *path);
static void chosen_cases(struct shell_files *files);
static void filter_cases(struct shell_files *files);
static void refusal_cases(struct shell_files *files);
static void folder_cases(struct shell_files *files);
static void leave_cases(struct shell_files *files);

/* The stand-in of kl_tr: a translation of the title when a case asks for one. */
const char *
kl_tr(
	const char *english)
{
	int same;

	if (!fake_translates)
		return NULL;
	same = strcmp(english, "Choose File");
	if (same == 0)
		return "Translated";
	return NULL;
}

/* The stand-in of wb_os_error_text. */
const char *
wb_os_error_text(
	int error)
{
	return strerror(error);
}

/* The stand-in of kl_file_chooser_open: what it starts with is copied, as libkeiland copies it. */
struct kl_file_chooser *
kl_file_chooser_open(
	struct wl_display *display,
	struct xdg_toplevel *parent,
	const struct kl_file_chooser_options *options,
	const struct kl_file_chooser_listener *listener,
	void *data)
{
	struct fake_chooser *made;
	size_t index;

	check(display == fake_display && parent == fake_parent, "the chooser is over the window");
	if (fake_fails) {
		errno = ENOTSUP;
		return NULL;
	}
	made = &fake_choosers[fake_opened % 32];
	fake_opened++;
	memset(made, 0, sizeof(*made));
	made->options = *options;
	snprintf(made->title, sizeof(made->title), "%s", options->title == NULL ? "" : options->title);
	snprintf(made->application, sizeof(made->application), "%s", options->application == NULL ? "" : options->application);
	snprintf(made->folder, sizeof(made->folder), "%s", options->folder == NULL ? "(none)" : options->folder);
	for (index = 0; index < options->filter_count && index < 2U; index++) {
		snprintf(made->labels[index], sizeof(made->labels[index]), "%s", options->filters[index].label);
		snprintf(made->extensions[index], sizeof(made->extensions[index]), "%s",
		    options->filters[index].extensions == NULL ? "(all)" : options->filters[index].extensions);
	}
	made->listener = listener;
	made->data = data;
	return (struct kl_file_chooser *)made;
}

/* The stand-in of kl_file_chooser_destroy. */
void
kl_file_chooser_destroy(
	struct kl_file_chooser *chooser)
{
	struct fake_chooser *made;

	made = (struct fake_chooser *)chooser;
	check(!made->destroyed, "a chooser is let go once");
	made->destroyed = 1;
	fake_destroyed++;
}

/* The stand-in of browser_view_files_answer. */
int
browser_view_files_answer(
	struct browser_view *view,
	uint64_t id,
	const char *const *paths,
	size_t count)
{
	struct shell_files *again;

	fake_answers++;
	memset(&fake_last, 0, sizeof(fake_last));
	fake_last.view = view;
	fake_last.id = id;
	fake_last.count = count;
	if (count != 0)
		snprintf(fake_last.path, sizeof(fake_last.path), "%s", paths[0]);

	/* The page asks again from inside the answer. */
	again = fake_again;
	fake_again = NULL;
	if (again != NULL)
		ask(again, fake_parent, view, id + 1U, BROWSER_FILE_OPEN, NULL);
	return 0;
}

/* Notes one check. */
static void
check(
	int good,
	const char *what)
{
	checks++;
	if (good)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* Starts over: no chooser and nothing counted. */
static void
reset(
	struct shell_files *files)
{
	shell_files_abort(files, NULL);
	memset(files, 0, sizeof(*files));
	memset(&fake_last, 0, sizeof(fake_last));
	fake_opened = 0;
	fake_destroyed = 0;
	fake_answers = 0;
	fake_fails = 0;
	fake_translates = 0;
	fake_again = NULL;
}

/* Hands files.c a request of the engine. */
static void
ask(
	struct shell_files *files,
	struct xdg_toplevel *parent,
	struct browser_view *view,
	uint64_t id,
	enum browser_file_operation operation,
	const char *extensions)
{
	struct browser_file_request request;

	memset(&request, 0, sizeof(request));
	request.id = id;
	request.operation = operation;
	request.extensions = extensions;
	shell_files_start(files, fake_display, parent, view, &request);
}

/* Ends the last chooser opened, as libkeiland would. */
static void
done(
	struct shell_files *files,
	unsigned result,
	const char *path)
{
	struct fake_chooser *made;

	(void)files;
	if (fake_opened == 0)
		return;
	made = &fake_choosers[(fake_opened - 1) % 32];
	made->listener->done(made->data, (struct kl_file_chooser *)made, result, path, 0);
}

/* Checks how many answers there were and what the last one was (path NULL: nothing chosen). */
static void
answered(
	const char *what,
	int answers,
	uint64_t id,
	const char *path)
{
	int good;

	good = fake_answers == answers;
	if (good && answers != 0) {
		good = fake_last.id == id;
		if (path == NULL)
			good = good && fake_last.count == 0;
		else
			good = good && fake_last.count == 1 && strcmp(fake_last.path, path) == 0;
	}
	check(good, what);
}

/* T1: a chosen path is answered in the main loop, and its folder starts the next chooser. */
static void
chosen_cases(
	struct shell_files *files)
{
	struct fake_chooser *made;

	reset(files);
	ask(files, fake_parent, fake_view, 7, BROWSER_FILE_OPEN, NULL);
	made = &fake_choosers[0];
	check(fake_opened == 1 && shell_files_open(files), "a request opens a chooser");
	check(made->options.mode == KL_FILE_CHOOSER_OPEN && strcmp(made->title, "Choose File") == 0, "it opens a file, and is titled");
	check(strcmp(made->application, "browser") == 0 && strcmp(made->folder, "(none)") == 0, "it is the browser's, from the home folder");
	done(files, KL_FILE_CHOOSER_CHOSEN, "/a/b/c.txt");
	answered("nothing is answered before the main loop", 0, 0, NULL);
	shell_files_round(files);
	answered("the path is answered", 1, 7, "/a/b/c.txt");
	check(fake_destroyed == 1 && !shell_files_open(files), "the chooser goes with its answer");
	shell_files_round(files);
	answered("once", 1, 7, "/a/b/c.txt");

	ask(files, fake_parent, fake_view, 8, BROWSER_FILE_OPEN, NULL);
	made = &fake_choosers[1];
	check(strcmp(made->folder, "/a/b") == 0, "the next one starts in the folder of the file chosen");
	done(files, KL_FILE_CHOOSER_CHOSEN, "/x");
	shell_files_round(files);
	ask(files, fake_parent, fake_view, 9, BROWSER_FILE_OPEN, NULL);
	check(strcmp(fake_choosers[2].folder, "/") == 0, "a file in the root keeps the root");
	done(files, KL_FILE_CHOOSER_CANCELLED, "");
	shell_files_round(files);
	ask(files, fake_parent, fake_view, 10, BROWSER_FILE_OPEN, NULL);
	check(strcmp(fake_choosers[3].folder, "/") == 0, "a cancel keeps the folder");
	shell_files_abort(files, NULL);

	/* The title in the desktop's language. */
	fake_translates = 1;
	ask(files, fake_parent, fake_view, 11, BROWSER_FILE_OPEN, NULL);
	check(strcmp(fake_choosers[4].title, "Translated") == 0, "the title is translated");
	shell_files_abort(files, NULL);

	/* The answer's page asks again from inside the answer. */
	reset(files);
	ask(files, fake_parent, fake_view, 12, BROWSER_FILE_OPEN, NULL);
	done(files, KL_FILE_CHOOSER_CHOSEN, "/a/d.txt");
	fake_again = files;
	shell_files_round(files);
	check(fake_opened == 2 && shell_files_open(files) && !fake_choosers[1].destroyed, "a request from inside an answer opens");
	shell_files_abort(files, NULL);
}

/* T2: the request's extensions make two filters. */
static void
filter_cases(
	struct shell_files *files)
{
	struct fake_chooser *made;

	reset(files);
	ask(files, fake_parent, fake_view, 1, BROWSER_FILE_OPEN, "png jpg");
	made = &fake_choosers[0];
	check(made->options.filter_count == 2 && made->options.filter == 0, "two filters, the page's first");
	check(strcmp(made->labels[0], "Files for this page") == 0 && strcmp(made->extensions[0], "png jpg") == 0, "the page's extensions");
	check(strcmp(made->labels[1], "All files") == 0 && strcmp(made->extensions[1], "(all)") == 0, "and every file");
	shell_files_abort(files, NULL);

	reset(files);
	ask(files, fake_parent, fake_view, 2, BROWSER_FILE_OPEN, NULL);
	check(fake_choosers[0].options.filter_count == 0, "no filter without extensions");
	shell_files_abort(files, NULL);
}

/* T3: what cannot be chosen is answered with nothing. */
static void
refusal_cases(
	struct shell_files *files)
{
	reset(files);
	ask(files, fake_parent, fake_view, 1, BROWSER_FILE_OPEN, NULL);
	done(files, KL_FILE_CHOOSER_CANCELLED, "");
	shell_files_round(files);
	answered("a cancel is answered with nothing", 1, 1, NULL);

	reset(files);
	fake_fails = 1;
	ask(files, fake_parent, fake_view, 2, BROWSER_FILE_OPEN, NULL);
	answered("a chooser that cannot open answers nothing", 1, 2, NULL);
	check(!shell_files_open(files), "and none is open");

	reset(files);
	ask(files, NULL, fake_view, 3, BROWSER_FILE_OPEN, NULL);
	answered("a tab not in front answers nothing", 1, 3, NULL);
	check(fake_opened == 0, "with no chooser");

	reset(files);
	ask(files, fake_parent, fake_view, 5, BROWSER_FILE_OPEN, NULL);
	ask(files, fake_parent, fake_other_view, 6, BROWSER_FILE_OPEN, NULL);
	answered("a second request answers nothing", 1, 6, NULL);
	check(fake_last.view == fake_other_view && fake_opened == 1 && fake_destroyed == 0, "and the first stays open");
	shell_files_abort(files, NULL);
}

/* T17: a folder is asked for as a folder, with no filter, and answered with its path; the next chooser starts beside it. */
static void
folder_cases(
	struct shell_files *files)
{
	struct fake_chooser *made;

	reset(files);
	ask(files, fake_parent, fake_view, 1, BROWSER_FILE_FOLDER, NULL);
	made = &fake_choosers[0];
	check(fake_opened == 1 && made->options.mode == KL_FILE_CHOOSER_FOLDER, "a folder is chosen");
	check(strcmp(made->title, "Choose Folder") == 0 && made->options.filter_count == 0, "titled, with no filter");
	done(files, KL_FILE_CHOOSER_CHOSEN, "/a/b/Trip");
	shell_files_round(files);
	answered("the folder is answered", 1, 1, "/a/b/Trip");
	ask(files, fake_parent, fake_view, 2, BROWSER_FILE_OPEN, NULL);
	check(strcmp(fake_choosers[1].folder, "/a/b") == 0, "the next chooser starts where the folder is");
	shell_files_abort(files, NULL);

	reset(files);
	ask(files, NULL, fake_view, 3, BROWSER_FILE_FOLDER, NULL);
	answered("a folder for a tab not in front answers nothing", 1, 3, NULL);
	check(fake_opened == 0, "with no chooser");
}

/* T4: a page left, a tab switched or closed. */
static void
leave_cases(
	struct shell_files *files)
{
	reset(files);
	ask(files, fake_parent, fake_view, 1, BROWSER_FILE_OPEN, NULL);
	ask(files, NULL, fake_view, 2, BROWSER_FILE_CANCEL, NULL);
	check(fake_destroyed == 0 && shell_files_open(files), "a cancel of another number does nothing");
	ask(files, NULL, fake_other_view, 1, BROWSER_FILE_CANCEL, NULL);
	check(fake_destroyed == 0 && shell_files_open(files), "a cancel of another view does nothing");
	ask(files, NULL, fake_view, 1, BROWSER_FILE_CANCEL, NULL);
	check(fake_destroyed == 1 && !shell_files_open(files), "the page's cancel closes the chooser");
	answered("with no answer", 0, 0, NULL);

	reset(files);
	ask(files, fake_parent, fake_view, 3, BROWSER_FILE_OPEN, NULL);
	shell_files_abort(files, fake_other_view);
	check(fake_destroyed == 0 && shell_files_open(files), "another view's abort does nothing");
	shell_files_drop(files, fake_other_view);
	check(fake_destroyed == 0 && shell_files_open(files), "another view's drop does nothing");
	shell_files_abort(files, fake_view);
	answered("an abort answers nothing chosen", 1, 3, NULL);
	check(fake_destroyed == 1 && !shell_files_open(files), "and closes");

	reset(files);
	ask(files, fake_parent, fake_view, 4, BROWSER_FILE_OPEN, NULL);
	done(files, KL_FILE_CHOOSER_CHOSEN, "/a/kept.txt");
	shell_files_abort(files, NULL);
	answered("an abort before the loop takes the answer", 1, 4, NULL);
	check(fake_destroyed == 1, "and closes");

	reset(files);
	ask(files, fake_parent, fake_view, 5, BROWSER_FILE_OPEN, NULL);
	done(files, KL_FILE_CHOOSER_CHOSEN, "/a/dropped.txt");
	shell_files_drop(files, fake_view);
	answered("a drop answers nothing at all", 0, 0, NULL);
	check(fake_destroyed == 1 && !shell_files_open(files), "and closes");
	shell_files_abort(files, NULL);
	shell_files_drop(files, fake_view);
	shell_files_round(files);
	answered("nothing is left to end", 0, 0, NULL);
}

int
main(void)
{
	static struct shell_files files;

	chosen_cases(&files);
	filter_cases(&files);
	refusal_cases(&files);
	folder_cases(&files);
	leave_cases(&files);
	printf("%d of %d checks failed\n", failures, checks);
	if (failures != 0) {
		printf("browser-shell-files-host-test: FAIL\n");
		return 1;
	}
	printf("browser-shell-files-host-test: PASS\n");
	return 0;
}
