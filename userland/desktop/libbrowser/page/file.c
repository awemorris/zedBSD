/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files a page asks the program for: a pressed <input type=file> hands
 * the program one request (page_file_open), the paths the program answers
 * with are read on a parse thread (page_file_answer), and the input gets the
 * files and hears of them in a later turn of the page (page_files_process).
 * A page has one request out at a time.  A webkitdirectory input asks for a
 * folder, which is walked on the parse thread; its files are read with their
 * paths from the folder.  The paths of a drop of files are read the same way
 * (page_file_job_start, drag.c).
 */

#include "page/page.h"
#include "base/job.h"
#include "base/os-file.h"
#include "bind/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most units of an accept attribute that are read. */
#define FILE_ACCEPT_UNITS	4096U

/* The most bytes of one token of an accept attribute, its NUL included (the longest type of the table is shorter). */
#define FILE_TOKEN_BYTES	128U

/* The most files of one answer, and the most bytes of them together: they are held in memory. */
#define FILE_COUNT_MAX		1000U
#define FILE_TOTAL_BYTES	(256U * 1024U * 1024U)

/* The most folders deep below a chosen one that are walked. */
#define FILE_FOLDER_DEPTH	64U

/* The warnings of files that are not given to the page; neither names a file. */
#define FILE_NOT_READ		"The chosen files could not be read."
#define FILE_TOO_LARGE		"The chosen files are too large for a page."

/* One path of an answer and, once read, its bytes and when it was changed; relative is its path from a folder chosen (NULL: none). */
struct page_file_read {
	char *path;
	char *relative;
	struct wb_buffer bytes;
	int64_t modified_ms;
};

/* An entry of a folder still to be looked at: its path, its path from the folder chosen, and how deep it is below that. */
struct page_file_step {
	char *path;
	char *relative;
	unsigned depth;
};

/*
 * The reading of the paths of an answer or of a drop, done off the page's
 * thread.  queued is set when a parse thread has the job; a job that could not
 * be queued was done on the page's thread.  A folder's job starts with the
 * folder's path alone and replaces it with the files it finds.  error is why
 * the reading stopped (0: none), and told what is told of each file.
 */
struct page_file_job {
	struct wb_job job;
	struct page_file_read *files;
	struct bind_file *told;
	size_t count;
	int folder;
	int queued;
	int error;
};

/* An extension and the type its files have. */
struct file_type {
	const char *extension;
	const char *type;
};

/* The types a file may have besides the pictures, sounds and videos of the links' table (page_media_type_at). */
static const struct file_type file_types[] = {
	{ "txt", "text/plain" },
	{ "html", "text/html" },
	{ "htm", "text/html" },
	{ "css", "text/css" },
	{ "js", "text/javascript" },
	{ "mjs", "text/javascript" },
	{ "json", "application/json" },
	{ "xml", "text/xml" },
	{ "csv", "text/csv" },
	{ "md", "text/markdown" },
	{ "pdf", "application/pdf" },
	{ "zip", "application/zip" },
	{ "svg", "image/svg+xml" },
	{ "tif", "image/tiff" },
	{ "tiff", "image/tiff" },
	{ "heic", "image/heic" },
	{ "mkv", "video/x-matroska" },
	{ "mpg", "video/mpeg" },
	{ "mpeg", "video/mpeg" },
	{ "doc", "application/msword" },
	{ "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
	{ "xls", "application/vnd.ms-excel" },
	{ "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
	{ "ppt", "application/vnd.ms-powerpoint" },
	{ "pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
	{ "woff2", "font/woff2" },
	{ "ttf", "font/ttf" },
};

static void file_job_work(struct wb_job *job);
static void file_job_free(struct wb_job *job);
static void file_job_ended(void *context);
static int file_job_walk(struct page_file_job *reading);
static int file_walk_list(struct page_file_job *reading, const struct page_file_step *folder, struct wb_vector *steps);
static int file_walk_keep(struct page_file_step *step, struct wb_vector *found);
static void file_steps_release(struct wb_vector *steps);
static void file_reads_free(struct page_file_read *files, size_t count);
static int file_name_add(void *context, const char *name);
static int file_name_order(const void *left, const void *right);
static char *file_copy(const char *text, size_t length);
static char *file_join(const char *folder, const char *name);
static int file_choose(struct page *page, struct dom_element *element, const struct bind_file *files, size_t count, int *changed);
static int file_announce(struct page *page, struct dom_element *element, int changed);
static void file_warn(struct page *page, int failure);
static int file_hold(struct page *page, struct dom_element **slot, struct dom_element *element);
static void file_let_go(struct page *page, struct dom_element **slot);
static int file_extensions(const struct dom_element *element, struct wb_buffer *out);
static int file_token_add(const char *token, struct wb_buffer *out);
static int file_extension_add(struct wb_buffer *out, const char *extension);
static int file_type_at(size_t index, const char **extension, const char **type);

/* Gives the page the program's file chooser (the calls and what they get back); NULL calls: none. */
void
page_set_file_chooser(
	struct page *page,
	const struct page_file_calls *calls,
	void *context)
{
	page->files.calls = calls;
	page->files.context = context;
}

/*
 * Asks the program for files for an input, using up the person's action.
 * Nothing is asked for what is not a file input, for a disabled one, while
 * another request waits, with no action of the person's (the console says so)
 * or with no chooser.  Returns 0 or an error number.
 */
int
page_file_open(
	struct page *page,
	struct dom_element *element)
{
	struct browser_file_request request;
	struct bind_window *window;
	struct vm_string *multiple;
	struct vm_string *folder;
	struct wb_buffer extensions;
	int input;
	int type;
	int disabled;
	int taken;
	int error;

	/* With no chooser of the program's, a press does nothing and keeps the person's action. */
	if (page->files.calls == NULL)
		return 0;

	/* Only a file input the person may use asks. */
	if (element == NULL)
		return 0;
	input = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_INPUT);
	if (!input)
		return 0;
	type = dom_input_type(element);
	if (type != DOM_INPUT_FILE)
		return 0;
	disabled = bind_element_disabled(element);
	if (disabled)
		return 0;

	/* One request at a time: a press while one waits keeps its action. */
	if (page->files.element != NULL)
		return 0;

	/* The request uses the person's action up. */
	window = page_input_window(page, &element->node);
	taken = bind_window_activation_take(window, 1);
	if (!taken) {
		bind_console(window, BIND_CONSOLE_WARN, "A file chooser opens only after the user's action.");
		return 0;
	}

	/* A webkitdirectory input takes a whole folder, whatever its accept says. */
	folder = dom_attribute_ascii(element, "webkitdirectory");

	/* The extensions the input's accept names, as a hint. */
	wb_buffer_init(&extensions);
	error = 0;
	if (folder == NULL)
		error = file_extensions(element, &extensions);
	if (error != 0) {
		wb_buffer_release(&extensions);
		return error;
	}

	/* The request the program hears, kept in the form it was asked even if the attributes change meanwhile. */
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_FILE_OPEN;
	multiple = dom_attribute_ascii(element, "multiple");
	if (multiple != NULL)
		request.multiple = 1;
	if (extensions.length != 0)
		request.extensions = wb_buffer_string(&extensions);
	page->files.folder = 0;
	if (folder != NULL) {
		page->files.folder = 1;
		request.operation = BROWSER_FILE_FOLDER;
		request.multiple = 1;
	}

	/* The input is kept until its answer; the program may answer from inside the call. */
	error = file_hold(page, &page->files.element, element);
	if (error != 0) {
		wb_buffer_release(&extensions);
		return error;
	}
	page->files.id = 0;
	page->files.answered = 0;
	error = page->files.calls->ask(page->files.context, &request, &page->files.id);
	wb_buffer_release(&extensions);
	if (error != 0) {
		file_let_go(page, &page->files.element);
		return error;
	}

	/* Succeeded: the program was asked. */
	return 0;
}

/*
 * Keeps the program's answer to the request of a number and starts reading
 * its paths (no path: nothing was chosen).  The input hears of it in
 * page_files_process, not here, since the program may answer while the
 * press's listeners run.  An input that takes one file takes the first path.
 * Returns 0, ENOENT when no request of that number waits, or ENOMEM.
 */
int
page_file_answer(
	struct page *page,
	uint64_t id,
	const char *const *paths,
	size_t count)
{
	struct vm_string *multiple;
	int error;

	/* Only the request waiting is answered, and once. */
	if (page->files.element == NULL ||
	    page->files.id != id ||
	    page->files.answered)
		return ENOENT;

	/* A folder is one path; an input that takes one file takes the first. */
	if (count > 1) {
		multiple = dom_attribute_ascii(page->files.element, "multiple");
		if (multiple == NULL || page->files.folder)
			count = 1;
	}

	/* The chosen ones are read off the page's thread; too many are not read at all. */
	if (count > 0) {
		error = page_file_job_start(page, paths, count, page->files.folder, &page->files.job);
		if (error != 0)
			return error;
	}

	/* The page's thread hears of it in a later turn. */
	page->files.answered = 1;
	page_wake(page);

	/* Succeeded: the answer is kept. */
	return 0;
}

/* Tells whether an answer, its paths read, waits for page_files_process. */
int
page_files_ready(
	const struct page *page)
{
	int done;

	/* No answer, or one that has nothing to read. */
	if (!page->files.answered)
		return 0;
	if (page->files.job == NULL)
		return 1;

	/* Succeeded: whether the reading is done. */
	done = page_file_job_done(page->files.job);
	return done;
}

/*
 * Ends an answered request: the input gets the files that were read and hears
 * input and change, or cancel when nothing was chosen, the files are the ones
 * it had or they could not be read (with a warning).  The request is let go
 * before the listeners run, so that they may ask again.  Returns 0 or an
 * error number.
 */
int
page_files_process(
	struct page *page)
{
	const struct bind_file *files;
	struct dom_element *element;
	struct page_file_job *reading;
	size_t count;
	int ready;
	int changed;
	int failure;
	int error;

	/* Only an answered request whose paths are read is ended. */
	ready = page_files_ready(page);
	if (!ready)
		return 0;

	/* The input, kept while its listeners run, and no longer waited for. */
	error = file_hold(page, &element, page->files.element);
	if (error != 0)
		return error;
	reading = page->files.job;
	file_let_go(page, &page->files.element);
	page->files.job = NULL;
	page->files.answered = 0;

	/* The files that were read go into the input, and the job's bytes go before any listener runs. */
	changed = 0;
	if (reading != NULL) {
		failure = page_file_job_files(reading, &files, &count);
		if (failure == 0) {
			failure = file_choose(page, element, files, count, &changed);
			if (failure != 0)
				file_warn(page, failure);
		}
		page_file_job_drop(reading);
	}

	/* The input hears how it ended. */
	error = file_announce(page, element, changed);
	file_let_go(page, &element);
	if (error != 0)
		return error;

	/* Succeeded: the input heard it. */
	return 0;
}

/*
 * Ends the request of a page that is left or destroyed: its reading is
 * dropped, and one still unanswered is canceled with the program.
 */
void
page_files_abandon(
	struct page *page)
{
	struct page_file_job *reading;
	uint64_t id;
	int waiting;

	/* No request. */
	if (page->files.element == NULL)
		return;

	/* The request goes first, so that an answer from inside the cancel finds none. */
	waiting = !page->files.answered;
	id = page->files.id;
	reading = page->files.job;
	file_let_go(page, &page->files.element);
	page->files.job = NULL;
	page->files.answered = 0;

	/* A reading still running tells nobody once it is dropped. */
	if (reading != NULL)
		page_file_job_drop(reading);

	/* The program is told when it has not answered. */
	if (waiting && page->files.calls != NULL)
		page->files.calls->cancel(page->files.context, id);
}

/* Tells the type a file of a name has by the extension after its last dot, or "" when none is known. */
const char *
page_file_type(
	const char *name)
{
	const char *dot;
	const char *extension;
	const char *type;
	char lower[FILE_TOKEN_BYTES];
	size_t length;
	size_t index;
	int character;
	int found;
	int same;

	/* The extension. */
	dot = strrchr(name, '.');
	if (dot == NULL)
		return "";
	length = strlen(dot + 1);
	if (length == 0 || length >= sizeof(lower))
		return "";

	/* In small letters. */
	for (index = 0; index <= length; index++) {
		character = (unsigned char)dot[index + 1];
		if (character >= 'A' && character <= 'Z')
			character += 'a' - 'A';
		lower[index] = (char)character;
	}

	/* The first row of the extension. */
	for (index = 0; ; index++) {
		found = file_type_at(index, &extension, &type);
		if (!found)
			break;
		same = strcmp(lower, extension);
		if (same == 0)
			return type;
	}

	/* Succeeded: no row has it. */
	return "";
}

/*
 * Starts reading paths, copied, on a parse thread; when none can take them,
 * they are read here.  folder says the one path is a folder to walk.  More
 * than an answer may hold are not read: the job ends with EFBIG.  Returns 0 or
 * ENOMEM.
 */
int
page_file_job_start(
	struct page *page,
	const char *const *paths,
	size_t count,
	int folder,
	struct page_file_job **job)
{
	struct page_file_job *reading;
	size_t index;
	size_t size;
	int error;

	/* The job, which wakes the page when it ends. */
	reading = calloc(1, sizeof(*reading));
	if (reading == NULL)
		return ENOMEM;
	reading->job.work = file_job_work;
	reading->job.free = file_job_free;
	reading->job.ended = file_job_ended;
	reading->job.ended_context = page;

	/* Too many are not read. */
	if (count > FILE_COUNT_MAX) {
		reading->error = EFBIG;
		*job = reading;
		return 0;
	}

	/* A place for each file. */
	reading->files = calloc(count, sizeof(*reading->files));
	if (reading->files == NULL) {
		free(reading);
		return ENOMEM;
	}
	reading->count = count;
	reading->folder = folder;

	/* Its own copy of each path, which the program may let go. */
	for (index = 0; index < count; index++) {
		wb_buffer_init(&reading->files[index].bytes);
		size = strlen(paths[index]) + 1U;
		reading->files[index].path = malloc(size);
		if (reading->files[index].path == NULL) {
			file_job_free(&reading->job);
			return ENOMEM;
		}
		memcpy(reading->files[index].path, paths[index], size);
	}

	/* Queued, or done here when no thread can take it. */
	error = wb_job_queue(&reading->job);
	if (error == 0)
		reading->queued = 1;
	else
		file_job_work(&reading->job);
	*job = reading;

	/* Succeeded: the paths are read or being read. */
	return 0;
}

/* Tells whether the reading of a job is done. */
int
page_file_job_done(
	struct page_file_job *job)
{
	int done;

	/* A job done on the page's thread is done. */
	if (!job->queued)
		return 1;

	/* Succeeded: whether the parse thread is done with it. */
	done = wb_job_done(&job->job);
	return done;
}

/*
 * Gives what was read of a job that is done, in the order of the paths; the
 * job keeps it.  Returns 0, or the errno that stopped it, with the console
 * told.
 */
int
page_file_job_files(
	struct page_file_job *job,
	const struct bind_file **files,
	size_t *count)
{
	const char *name;
	const char *slash;
	size_t index;
	int failure;

	/* What stopped the reading, or what is told of each file (an empty folder has none). */
	*files = NULL;
	*count = 0;
	failure = job->error;
	if (failure == 0 && job->count != 0) {
		job->told = calloc(job->count, sizeof(*job->told));
		if (job->told == NULL)
			failure = ENOMEM;
	}
	if (failure != 0) {
		file_warn(job->job.ended_context, failure);
		return failure;
	}
	for (index = 0; index < job->count; index++) {
		name = job->files[index].path;
		slash = strrchr(name, '/');
		if (slash != NULL)
			name = slash + 1;
		job->told[index].name = name;
		job->told[index].type = page_file_type(name);
		job->told[index].modified_ms = job->files[index].modified_ms;
		job->told[index].data = job->files[index].bytes.data;
		job->told[index].length = job->files[index].bytes.length;
		job->told[index].relative = job->files[index].relative;
	}
	*files = job->told;
	*count = job->count;

	/* Succeeded: the files are given. */
	return 0;
}

/* Lets a job go: a queued one is dropped (and freed once it is not running), one done here is freed. */
void
page_file_job_drop(
	struct page_file_job *job)
{
	if (job->queued)
		wb_job_drop(&job->job);
	else
		file_job_free(&job->job);
}

/*
 * Puts files into a file input, in place of those it had, and tells it input
 * and change when they differ; an input that takes one file takes none of
 * several.  Returns 0 or an error number.
 */
int
page_file_put(
	struct page *page,
	struct dom_element *element,
	const struct bind_file *files,
	size_t count)
{
	struct vm_string *multiple;
	int changed;
	int error;

	/* Only an input that takes this many. */
	multiple = dom_attribute_ascii(element, "multiple");
	if (multiple == NULL && count > 1)
		return 0;

	/* The files, then their events. */
	changed = 0;
	error = file_choose(page, element, files, count, &changed);
	if (error != 0 || !changed)
		return error;
	error = file_announce(page, element, 1);
	if (error != 0)
		return error;

	/* Succeeded: the input has the files. */
	return 0;
}

/* Reads each file, all of them together within the limit, stopping at the first that fails or when the job is dropped. */
static void
file_job_work(
	struct wb_job *job)
{
	struct page_file_job *reading;
	struct page_file_read *file;
	size_t remaining;
	size_t index;
	int dropped;

	reading = (struct page_file_job *)job;

	/* A folder is walked first, for the files in it. */
	if (reading->folder) {
		reading->error = file_job_walk(reading);
		if (reading->error != 0)
			return;
	}

	/* The files, one after another. */
	remaining = FILE_TOTAL_BYTES;
	for (index = 0; index < reading->count; index++) {
		/* A page that was left wants no more. */
		dropped = wb_job_dropped(job);
		if (dropped) {
			reading->error = ECANCELED;
			return;
		}

		/* The file, within what the others left. */
		file = &reading->files[index];
		reading->error = wb_os_file_read_regular(file->path, remaining, &file->bytes, &file->modified_ms);
		if (reading->error != 0)
			return;
		remaining -= file->bytes.length;
	}
}

/* Frees a job with its paths and bytes. */
static void
file_job_free(
	struct wb_job *job)
{
	struct page_file_job *reading;

	reading = (struct page_file_job *)job;
	file_reads_free(reading->files, reading->count);
	free(reading->told);
	free(reading);
}

/* Wakes the page's thread when a parse thread has read the files. */
static void
file_job_ended(
	void *context)
{
	page_wake(context);
}

/*
 * Replaces a folder's job's path with the files in it, in the order of their
 * names, a folder's files where the folder is.  A link to a folder, a pipe
 * and a device are left out.  Returns 0, EFBIG (too many files or folders too
 * deep), ECANCELED (the job was dropped) or why something could not be read.
 */
static int
file_job_walk(
	struct page_file_job *reading)
{
	struct wb_vector steps;
	struct wb_vector found;
	struct page_file_step step;
	const char *root;
	const char *name;
	size_t length;
	size_t at;
	int kind;
	int error;

	/* The chosen path without the slashes it ends with (the root keeps its one). */
	root = reading->files[0].path;
	length = strlen(root);
	while (length > 1 && root[length - 1] == '/')
		length--;

	/* The walk starts with the folder, named after its last slash (the root has no name). */
	wb_vector_init(&steps, sizeof(struct page_file_step));
	wb_vector_init(&found, sizeof(struct page_file_read));
	at = length;
	while (at > 0 && root[at - 1] != '/')
		at--;
	name = root + at;
	memset(&step, 0, sizeof(step));
	step.path = file_copy(root, length);
	step.relative = file_copy(name, length - at);
	if (step.path == NULL || step.relative == NULL) {
		free(step.path);
		free(step.relative);
		return ENOMEM;
	}
	error = file_walk_list(reading, &step, &steps);
	free(step.path);
	free(step.relative);

	/* The entries left, the next one last. */
	while (error == 0 && steps.count != 0) {
		step = *(struct page_file_step *)wb_vector_at(&steps, steps.count - 1);
		wb_vector_pop(&steps);

		/* What the entry is; a folder's entries are next, and only a file is kept. */
		error = wb_os_file_kind(step.path, &kind);
		if (error == 0 && kind == WB_OS_FILE_DIRECTORY) {
			if (step.depth > FILE_FOLDER_DEPTH)
				error = EFBIG;
			else
				error = file_walk_list(reading, &step, &steps);
		}
		if (error == 0 && kind == WB_OS_FILE_REGULAR)
			error = file_walk_keep(&step, &found);
		free(step.path);
		free(step.relative);
	}

	/* What is left when the walk stops early. */
	file_steps_release(&steps);
	if (error != 0) {
		file_reads_free(found.items, found.count);
		return error;
	}

	/* The files found take the folder's place. */
	file_reads_free(reading->files, reading->count);
	reading->files = found.items;
	reading->count = found.count;

	/* Succeeded: the folder's files are to be read. */
	return 0;
}

/*
 * Adds a folder's entries to the steps of a walk, the first name last so that
 * it is taken first.
 */
static int
file_walk_list(
	struct page_file_job *reading,
	const struct page_file_step *folder,
	struct wb_vector *steps)
{
	struct wb_vector names;
	struct page_file_step step;
	char *name;
	size_t index;
	int dropped;
	int error;

	/* A page that was left wants no more. */
	dropped = wb_job_dropped(&reading->job);
	if (dropped)
		return ECANCELED;

	/* The folder's names, in the order of their bytes. */
	wb_vector_init(&names, sizeof(char *));
	error = wb_os_list(folder->path, file_name_add, &names);
	if (error == 0 && names.count > 1)
		qsort(names.items, names.count, sizeof(char *), file_name_order);

	/* A step for each, from the last. */
	for (index = names.count; error == 0 && index > 0; index--) {
		name = *(char **)wb_vector_at(&names, index - 1);
		step.path = file_join(folder->path, name);
		step.relative = file_join(folder->relative, name);
		step.depth = folder->depth + 1U;
		if (step.path == NULL || step.relative == NULL)
			error = ENOMEM;
		if (error == 0)
			error = wb_vector_push(steps, &step);
		if (error != 0) {
			free(step.path);
			free(step.relative);
		}
	}

	/* The names are copied into the steps. */
	for (index = 0; index < names.count; index++)
		free(*(char **)wb_vector_at(&names, index));
	wb_vector_release(&names);
	if (error != 0)
		return error;

	/* Succeeded: the folder's entries are next. */
	return 0;
}

/* Keeps a file of a walk, taking its paths; too many end the walk. */
static int
file_walk_keep(
	struct page_file_step *step,
	struct wb_vector *found)
{
	struct page_file_read file;
	int error;

	/* No more than an answer may hold. */
	if (found->count >= FILE_COUNT_MAX)
		return EFBIG;

	/* The file, with its bytes still to be read. */
	memset(&file, 0, sizeof(file));
	file.path = step->path;
	file.relative = step->relative;
	wb_buffer_init(&file.bytes);
	error = wb_vector_push(found, &file);
	if (error != 0)
		return error;

	/* The paths are the file's now. */
	step->path = NULL;
	step->relative = NULL;

	/* Succeeded: the file is to be read. */
	return 0;
}

/* Frees the steps a walk did not take. */
static void
file_steps_release(
	struct wb_vector *steps)
{
	struct page_file_step *step;
	size_t index;

	for (index = 0; index < steps->count; index++) {
		step = wb_vector_at(steps, index);
		free(step->path);
		free(step->relative);
	}
	wb_vector_release(steps);
}

/* Frees an array of files with their paths and bytes. */
static void
file_reads_free(
	struct page_file_read *files,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++) {
		free(files[index].path);
		free(files[index].relative);
		wb_buffer_release(&files[index].bytes);
	}
	free(files);
}

/* Keeps a copy of a name of a folder. */
static int
file_name_add(
	void *context,
	const char *name)
{
	struct wb_vector *names;
	char *copy;
	int error;

	/* The copy. */
	names = context;
	copy = file_copy(name, strlen(name));
	if (copy == NULL)
		return ENOMEM;
	error = wb_vector_push(names, &copy);
	if (error != 0) {
		free(copy);
		return error;
	}

	/* Succeeded: the next name. */
	return 0;
}

/* Orders two names by their bytes. */
static int
file_name_order(
	const void *left,
	const void *right)
{
	int order;

	order = strcmp(*(const char *const *)left, *(const char *const *)right);

	/* Succeeded: the order. */
	return order;
}

/* Copies length bytes into a string of their own (NULL with no memory). */
static char *
file_copy(
	const char *text,
	size_t length)
{
	char *copy;

	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the copy. */
	return copy;
}

/*
 * Joins a folder's path and a name with a slash, with none after an empty path
 * or one that ends in a slash (NULL with no memory).
 */
static char *
file_join(
	const char *folder,
	const char *name)
{
	char *joined;
	size_t folder_length;
	size_t name_length;
	size_t slash;

	/* Whether a slash goes between them. */
	folder_length = strlen(folder);
	name_length = strlen(name);
	slash = 0;
	if (folder_length != 0 && folder[folder_length - 1] != '/')
		slash = 1;

	/* The joined path. */
	joined = malloc(folder_length + slash + name_length + 1U);
	if (joined == NULL)
		return NULL;
	memcpy(joined, folder, folder_length);
	if (slash != 0)
		joined[folder_length] = '/';
	memcpy(joined + folder_length + slash, name, name_length + 1U);

	/* Succeeded: the path. */
	return joined;
}

/* Makes the Files of what was read in the window of the input's document, and gives them to the input. */
static int
file_choose(
	struct page *page,
	struct dom_element *element,
	const struct bind_file *files,
	size_t count,
	int *changed)
{
	struct bind_window *window;
	int error;

	window = page_input_window(page, &element->node);
	error = bind_input_files_choose(window, element, files, count, changed);

	/* Succeeded or not, as the binding answered. */
	return error;
}

/* Tells the input how its request ended: cancel when nothing changed, else input, then change. */
static int
file_announce(
	struct page *page,
	struct dom_element *element,
	int changed)
{
	struct bind_window *window;
	int canceled;
	int error;

	/* Nothing changed: the input hears cancel. */
	window = page_input_window(page, &element->node);
	if (!changed) {
		error = bind_fire_event(window, &element->node, "cancel", BIND_EVENT_BUBBLES, &canceled);
		return error;
	}

	/* The new files: input, then change. */
	error = bind_fire_event(window, &element->node, "input", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, &canceled);
	if (error != 0)
		return error;
	window = page_input_window(page, &element->node);
	error = bind_fire_event(window, &element->node, "change", BIND_EVENT_BUBBLES, &canceled);

	/* Succeeded or not, as the last event was fired. */
	return error;
}

/* Writes why files are not given to the page to its console. */
static void
file_warn(
	struct page *page,
	int failure)
{
	struct bind_window *window;

	/* A page with no document has no console to tell. */
	if (page->document == NULL)
		return;
	window = page_input_window(page, &page->document->node);
	if (failure == EFBIG)
		bind_console(window, BIND_CONSOLE_WARN, FILE_TOO_LARGE);
	else
		bind_console(window, BIND_CONSOLE_WARN, FILE_NOT_READ);
}

/* Keeps an element in a slot as a root of the page's heap (the only place this file adds one). */
static int
file_hold(
	struct page *page,
	struct dom_element **slot,
	struct dom_element *element)
{
	int error;

	/* The root. */
	*slot = element;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)slot);
	if (error != 0) {
		*slot = NULL;
		return error;
	}

	/* Succeeded: the element lasts. */
	return 0;
}

/* Lets a slot's element go (the only place this file removes a root). */
static void
file_let_go(
	struct page *page,
	struct dom_element **slot)
{
	vm_heap_remove_root(page->heap, (struct vm_cell **)slot);
	*slot = NULL;
}

/*
 * Writes the extensions an input's accept names, separated by spaces, each
 * once and in accept's order; nothing when it names none.
 */
static int
file_extensions(
	const struct dom_element *element,
	struct wb_buffer *out)
{
	struct vm_string *accept;
	char token[FILE_TOKEN_BYTES];
	size_t length;
	size_t used;
	size_t at;
	uint16_t unit;
	int gap;
	int bad;
	int error;

	/* No accept: any file. */
	accept = dom_attribute_ascii(element, "accept");
	if (accept == NULL)
		return 0;
	length = accept->length;
	if (length > FILE_ACCEPT_UNITS)
		length = FILE_ACCEPT_UNITS;

	/* Each token between commas, its spaces around taken off, in small ASCII letters; the end closes the last. */
	used = 0;
	gap = 0;
	bad = 0;
	for (at = 0; at <= length; at++) {
		/* A token cut by the limit is not taken. */
		if (at == length && length < accept->length)
			break;
		unit = ',';
		if (at < length)
			unit = vm_string_at(accept, at);

		/* A comma closes the token. */
		if (unit == ',') {
			token[used] = '\0';
			if (used != 0 && !bad) {
				error = file_token_add(token, out);
				if (error != 0)
					return error;
			}
			used = 0;
			gap = 0;
			bad = 0;
			continue;
		}

		/* A space before the token is left out; one inside it spoils it. */
		if (unit == ' ' || unit == '\t' || unit == '\n' || unit == '\f' || unit == '\r') {
			if (used != 0)
				gap = 1;
			continue;
		}

		/* A letter, digit or mark of a token. */
		if (gap || unit >= 0x80U || used + 1U >= sizeof(token)) {
			bad = 1;
			continue;
		}
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		token[used] = (char)unit;
		used++;
	}

	/* Succeeded: the extensions are written. */
	return 0;
}

/*
 * Adds the extensions one token of accept names: ".ext" its own, a picture,
 * sound or video class with a star every one of the class, a type every one
 * of that type; anything else none.
 */
static int
file_token_add(
	const char *token,
	struct wb_buffer *out)
{
	const char *extension;
	const char *type;
	const char *slash;
	const char *dot;
	const char *cursor;
	size_t length;
	size_t prefix;
	size_t index;
	int wildcard;
	int differs;
	int found;
	int error;

	/* ".ext": what follows the last dot, of letters, digits, _, - and +. */
	if (token[0] == '.') {
		dot = strrchr(token, '.');
		for (cursor = dot + 1; *cursor != '\0'; cursor++) {
			if ((*cursor >= 'a' && *cursor <= 'z') ||
			    (*cursor >= '0' && *cursor <= '9') ||
			    *cursor == '_' ||
			    *cursor == '-' ||
			    *cursor == '+')
				continue;
			return 0;
		}
		if (dot[1] == '\0')
			return 0;
		error = file_extension_add(out, dot + 1);
		if (error != 0)
			return error;

		/* Succeeded: the extension is named. */
		return 0;
	}

	/* A type: what is neither is dropped. */
	slash = strchr(token, '/');
	if (slash == NULL)
		return 0;

	/* A class with a star takes the pictures, sounds or videos; the class is matched with its slash. */
	length = strlen(token);
	wildcard = 0;
	prefix = (size_t)(slash - token) + 1U;
	if (length == prefix + 1U && token[prefix] == '*') {
		differs = strcmp(token, "image/*");
		if (differs != 0)
			differs = strcmp(token, "audio/*");
		if (differs != 0)
			differs = strcmp(token, "video/*");
		if (differs != 0)
			return 0;
		wildcard = 1;
	}

	/* Every row of the class, or of the type. */
	for (index = 0; ; index++) {
		found = file_type_at(index, &extension, &type);
		if (!found)
			break;
		if (wildcard)
			differs = strncmp(type, token, prefix);
		else
			differs = strcmp(type, token);
		if (differs != 0)
			continue;
		error = file_extension_add(out, extension);
		if (error != 0)
			return error;
	}

	/* Succeeded: the type's extensions are named. */
	return 0;
}

/* Appends an extension to the list, unless it is in it already. */
static int
file_extension_add(
	struct wb_buffer *out,
	const char *extension)
{
	size_t length;
	size_t at;
	size_t end;
	int differs;
	int error;

	/* Named already. */
	length = strlen(extension);
	for (at = 0; at < out->length; at = end + 1U) {
		for (end = at; end < out->length && out->data[end] != ' '; end++)
			continue;
		differs = 1;
		if (end - at == length)
			differs = memcmp(out->data + at, extension, length);
		if (differs == 0)
			return 0;
	}

	/* A space between, then the extension. */
	if (out->length != 0) {
		error = wb_buffer_append_byte(out, ' ');
		if (error != 0)
			return error;
	}
	error = wb_buffer_append(out, extension, length);
	if (error != 0)
		return error;

	/* Succeeded: the list has it. */
	return 0;
}

/* Gives the index-th row of the types known, the links' pictures, sounds and videos first: 1, or 0 past the last. */
static int
file_type_at(
	size_t index,
	const char **extension,
	const char **type)
{
	const char *media_extension;
	const char *media_type;
	size_t media;
	int found;

	/* A row of the links' table. */
	found = page_media_type_at(index, extension, type);
	if (found)
		return 1;

	/* Past them, this file's: counted from the end of theirs. */
	for (media = 0; ; media++) {
		found = page_media_type_at(media, &media_extension, &media_type);
		if (!found)
			break;
	}
	index -= media;
	if (index >= sizeof(file_types) / sizeof(file_types[0]))
		return 0;
	*extension = file_types[index].extension;
	*type = file_types[index].type;

	/* Succeeded: the row is given. */
	return 1;
}
