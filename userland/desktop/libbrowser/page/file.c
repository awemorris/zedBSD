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
 * A page has one request out at a time.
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

/* The warnings of files that are not put into the input; neither names a file. */
#define FILE_NOT_READ		"The chosen files could not be read."
#define FILE_TOO_LARGE		"The chosen files are too large for a page."

/* One path of an answer and, once read, its bytes and when it was changed. */
struct page_file_read {
	char *path;
	struct wb_buffer bytes;
	int64_t modified_ms;
};

/*
 * The reading of an answer's paths, done off the page's thread.  queued is
 * set when a parse thread has the job; a job that could not be queued was
 * done on the page's thread.  error is why the reading stopped (0: none).
 */
struct page_file_job {
	struct wb_job job;
	struct page_file_read *files;
	size_t count;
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

static int file_job_start(struct page *page, const char *const *paths, size_t count);
static void file_job_work(struct wb_job *job);
static void file_job_free(struct wb_job *job);
static void file_job_ended(void *context);
static void file_job_release(struct page_file_job *reading);
static int file_choose(struct page *page, struct dom_element *element, const struct page_file_job *reading, int *changed);
static int file_announce(struct page *page, struct dom_element *element, int changed, int failure);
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

	/* The extensions the input's accept names, as a hint. */
	wb_buffer_init(&extensions);
	error = file_extensions(element, &extensions);
	if (error != 0) {
		wb_buffer_release(&extensions);
		return error;
	}

	/* The request the program hears. */
	memset(&request, 0, sizeof(request));
	request.operation = BROWSER_FILE_OPEN;
	multiple = dom_attribute_ascii(element, "multiple");
	if (multiple != NULL)
		request.multiple = 1;
	if (extensions.length != 0)
		request.extensions = wb_buffer_string(&extensions);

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

	/* An input that takes one file takes the first. */
	if (count > 1) {
		multiple = dom_attribute_ascii(page->files.element, "multiple");
		if (multiple == NULL)
			count = 1;
	}

	/* Too many are not read; the chosen ones are read off the page's thread. */
	if (count > FILE_COUNT_MAX) {
		page->files.error = EFBIG;
	} else if (count > 0) {
		error = file_job_start(page, paths, count);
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

	/* A job done on the page's thread is done. */
	if (!page->files.job->queued)
		return 1;

	/* Succeeded: whether the parse thread is done with it. */
	done = wb_job_done(&page->files.job->job);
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
	struct dom_element *element;
	struct page_file_job *reading;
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
	failure = page->files.error;
	file_let_go(page, &page->files.element);
	page->files.job = NULL;
	page->files.error = 0;
	page->files.answered = 0;

	/* The files that were read go into the input, and the job's bytes go before any listener runs. */
	changed = 0;
	if (reading != NULL) {
		failure = reading->error;
		if (failure == 0)
			failure = file_choose(page, element, reading, &changed);
		file_job_release(reading);
	}

	/* The input hears how it ended. */
	error = file_announce(page, element, changed, failure);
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
	page->files.error = 0;
	page->files.answered = 0;

	/* A reading still running tells nobody once it is dropped. */
	if (reading != NULL)
		file_job_release(reading);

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
 * Starts reading the paths of an answer, copied, on a parse thread; when none
 * can take it, they are read here.  Returns 0 or ENOMEM.
 */
static int
file_job_start(
	struct page *page,
	const char *const *paths,
	size_t count)
{
	struct page_file_job *reading;
	size_t index;
	size_t size;
	int error;

	/* The job and a place for each file. */
	reading = calloc(1, sizeof(*reading));
	if (reading == NULL)
		return ENOMEM;
	reading->files = calloc(count, sizeof(*reading->files));
	if (reading->files == NULL) {
		free(reading);
		return ENOMEM;
	}
	reading->count = count;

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
	reading->job.work = file_job_work;
	reading->job.free = file_job_free;
	reading->job.ended = file_job_ended;
	reading->job.ended_context = page;
	error = wb_job_queue(&reading->job);
	if (error == 0)
		reading->queued = 1;
	else
		file_job_work(&reading->job);
	page->files.job = reading;

	/* Succeeded: the paths are read or being read. */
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
	size_t index;

	reading = (struct page_file_job *)job;
	for (index = 0; index < reading->count; index++) {
		free(reading->files[index].path);
		wb_buffer_release(&reading->files[index].bytes);
	}
	free(reading->files);
	free(reading);
}

/* Wakes the page's thread when a parse thread has read the files. */
static void
file_job_ended(
	void *context)
{
	page_wake(context);
}

/* Lets a job go: a queued one is dropped (and freed once it is not running), one done here is freed. */
static void
file_job_release(
	struct page_file_job *reading)
{
	if (reading->queued)
		wb_job_drop(&reading->job);
	else
		file_job_free(&reading->job);
}

/* Puts the files a job read into the input, by the name after each path's last slash. */
static int
file_choose(
	struct page *page,
	struct dom_element *element,
	const struct page_file_job *reading,
	int *changed)
{
	struct bind_window *window;
	struct bind_file *files;
	const char *name;
	const char *slash;
	size_t index;
	int error;

	/* What is told of each file. */
	files = calloc(reading->count, sizeof(*files));
	if (files == NULL)
		return ENOMEM;
	for (index = 0; index < reading->count; index++) {
		name = reading->files[index].path;
		slash = strrchr(name, '/');
		if (slash != NULL)
			name = slash + 1;
		files[index].name = name;
		files[index].type = page_file_type(name);
		files[index].modified_ms = reading->files[index].modified_ms;
		files[index].data = reading->files[index].bytes.data;
		files[index].length = reading->files[index].bytes.length;
	}

	/* The Files are made in the window of the input's document. */
	window = page_input_window(page, &element->node);
	error = bind_input_files_choose(window, element, files, reading->count, changed);
	free(files);

	/* Succeeded or not, as the binding answered. */
	return error;
}

/* Tells the input how its request ended: a warning when the files are not put into it, then its events. */
static int
file_announce(
	struct page *page,
	struct dom_element *element,
	int changed,
	int failure)
{
	struct bind_window *window;
	int canceled;
	int error;

	/* Why the files are not in the input. */
	window = page_input_window(page, &element->node);
	if (failure == EFBIG)
		bind_console(window, BIND_CONSOLE_WARN, FILE_TOO_LARGE);
	else if (failure != 0)
		bind_console(window, BIND_CONSOLE_WARN, FILE_NOT_READ);

	/* Nothing changed: the input hears cancel. */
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
