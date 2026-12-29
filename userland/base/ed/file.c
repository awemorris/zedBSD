/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements file I/O, pipe I/O, and shell escapes for ed.
 */

#include "userland/base/common/command.h"
#include "userland/base/ed/editor.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int read_stream_into_buffer(struct ed_editor *editor, FILE *stream, struct ed_buffer *dest, size_t *bytes_out);
static int expand_shell_command(struct ed_editor *editor, const char *raw, char **expanded_out, int *was_expanded);
static int write_pipe(struct ed_editor *editor, const char *command, size_t first, size_t last);

/*
 * Prints the byte count of a completed read or write unless -s is active.
 */
void
ed_print_byte_count(
	const struct ed_editor *editor,
	size_t bytes)
{
	/* Suppresses byte counts in silent mode. */
	if (editor->silent)
		return;

	printf("%zu\n", bytes);
}

/*
 * Reads path or !command into a fresh buffer and installs it on complete success.
 *
 * On any failure, editor->buffer, remembered filename, and modified stay intact.
 */
int
ed_edit_file(
	struct ed_editor *editor,
	const char *path,
	int is_startup)
{
	struct ed_buffer temp;
	FILE *stream;
	size_t bytes;
	int is_pipe;
	int status;
	int saved_errno;
	int closed;
	char *name_copy;

	ed_buffer_init(&temp);
	is_pipe = (path[0] == '!');
	bytes = 0;

	/* Opens either a shell command pipeline or a regular file stream. */
	if (is_pipe) {
		ed_restore_default_signals();
		stream = popen(path + 1, "r");
		ed_install_signals();
	} else {
		stream = fopen(path, "r");
	}

	/* Handles an open failure; startup continues with an empty buffer. */
	if (stream == NULL) {
		saved_errno = errno;
		if (is_startup) {
			fprintf(stderr, "ed: %s: %s\n", path,
				strerror(saved_errno));
			if (!is_pipe) {
				name_copy = strdup(path);
				if (name_copy != NULL) {
					free(editor->filename);
					editor->filename = name_copy;
				}
			}
			if (is_pipe || saved_errno != ENOENT)
				editor->error = 1;

			/* Reports startup open failure handled without aborting. */
			return 0;
		}
		errno = saved_errno;
		return ed_editor_fail(editor, strerror(saved_errno));
	}

	/* Reads the entire input into a temporary buffer before committing. */
	status = read_stream_into_buffer(editor, stream, &temp, &bytes);
	saved_errno = errno;

	/* Closes the pipeline or file stream and propagates any close error. */
	if (is_pipe) {
		closed = pclose(stream);
		if (closed < 0 && status == 0) {
			status = -1;
			saved_errno = errno;
		}
	} else {
		closed = fclose(stream);
		if (closed != 0 && status == 0) {
			status = -1;
			saved_errno = errno;
		}
	}

	/* Aborts without replacing the live buffer if reading or closing failed. */
	if (status != 0) {
		ed_buffer_free(&temp);
		if (is_startup) {
			if (!is_pipe) {
				name_copy = strdup(path);
				if (name_copy != NULL) {
					free(editor->filename);
					editor->filename = name_copy;
				}
			}
			fprintf(stderr, "ed: %s: %s\n", path,
				editor->last_error[0] != '\0' ? editor->last_error : strerror(saved_errno));
			editor->error = 1;

			/* Reports startup read failure handled with empty buffer. */
			return 0;
		}
		errno = saved_errno;
		if (editor->last_error[0] == '\0')
			(void)ed_editor_fail(editor, strerror(saved_errno));
		return -1;
	}

	/* Updates the remembered filename only for non-pipe reads. */
	if (!is_pipe) {
		name_copy = strdup(path);
		if (name_copy == NULL) {
			ed_buffer_free(&temp);
			return ed_editor_fail(editor, "out of memory");
		}
		free(editor->filename);
		editor->filename = name_copy;
	}

	/* Replaces the live buffer, clears undo and marks, and prints the count. */
	ed_buffer_move(&editor->buffer, &temp);
	ed_buffer_free(&editor->undo);
	editor->have_undo = 0;
	memset(editor->marks, 0, sizeof(editor->marks));
	memset(editor->undo_marks, 0, sizeof(editor->undo_marks));
	editor->modified = 0;
	ed_print_byte_count(editor, bytes);

	/* Succeeded: the buffer holds the new contents. */
	return 0;
}

/*
 * Reads path or !command into a temporary buffer and splices it after after_line.
 *
 * On any failure, editor->buffer, remembered filename, and modified stay intact.
 */
int
ed_read_file_at(
	struct ed_editor *editor,
	const char *path,
	size_t after_line)
{
	struct ed_buffer temp;
	FILE *stream;
	size_t bytes;
	size_t index;
	size_t start_after;
	size_t saved_current;
	int is_pipe;
	int status;
	int saved_errno;
	int closed;
	char *name_copy;

	ed_buffer_init(&temp);
	is_pipe = (path[0] == '!');
	bytes = 0;

	/* Opens either a shell command pipeline or a file stream. */
	if (is_pipe) {
		ed_restore_default_signals();
		stream = popen(path + 1, "r");
		ed_install_signals();
	} else {
		stream = fopen(path, "r");
	}

	if (stream == NULL)
		return ed_editor_fail(editor, strerror(errno));

	/* Reads the entire input into temp before mutating editor->buffer. */
	status = read_stream_into_buffer(editor, stream, &temp, &bytes);
	saved_errno = errno;

	if (is_pipe) {
		closed = pclose(stream);
		if (closed < 0 && status == 0) {
			status = -1;
			saved_errno = errno;
		}
	} else {
		closed = fclose(stream);
		if (closed != 0 && status == 0) {
			status = -1;
			saved_errno = errno;
		}
	}

	if (status != 0) {
		ed_buffer_free(&temp);
		errno = saved_errno;
		if (editor->last_error[0] == '\0')
			(void)ed_editor_fail(editor, strerror(saved_errno));
		return -1;
	}

	/* Snapshots and splices lines when any were read, rolling back on OOM. */
	if (temp.count != 0) {
		if (ed_editor_snapshot(editor) != 0) {
			ed_buffer_free(&temp);
			return -1;
		}
		start_after = after_line;
		saved_current = editor->buffer.current;
		for (index = 0; index < temp.count; index++) {
			status = ed_buffer_insert(&editor->buffer,
						  after_line++,
						  temp.lines[index].text,
						  temp.lines[index].length);
			if (status != 0) {
				if (index != 0) {
					(void)ed_buffer_delete(&editor->buffer,
							       start_after + 1,
							       start_after + index);
					editor->buffer.current = saved_current;
				}
				ed_buffer_free(&temp);
				return ed_editor_fail(editor, "out of memory");
			}
		}
		editor->modified = 1;
	}
	ed_buffer_free(&temp);

	/* Remembers the filename for r only when no filename was remembered yet. */
	if (!is_pipe && editor->filename == NULL) {
		name_copy = strdup(path);
		if (name_copy == NULL)
			return ed_editor_fail(editor, "out of memory");
		editor->filename = name_copy;
	}

	ed_print_byte_count(editor, bytes);

	/* Succeeded: lines were spliced and byte count reported. */
	return 0;
}

/*
 * Writes the 1-based inclusive range [first, last] to path or !command.
 *
 * When the buffer is empty, first == 0 && last == 0 writes a 0-byte file.
 */
int
ed_write_file(
	struct ed_editor *editor,
	const char *path,
	size_t first,
	size_t last)
{
	struct stat information;
	struct sigaction ignore;
	struct sigaction previous_pipe;
	struct sigaction previous_size;
	sigset_t blocked;
	sigset_t previous_mask;
	int descriptor;
	int regular;
	int error;
	int saved;
	int closed;
	int fresh;
	int flags;
	off_t offset;
	size_t line_no;
	size_t length;
	size_t bytes;

	/* Dispatches pipe writes without touching regular-file signal/fsync logic. */
	if (path[0] == '!')
		return write_pipe(editor, path + 1, first, last);

	/* Flushes printed output first in case path aliases standard output. */
	(void)fflush(stdout);

	/* Opens or creates the target file without truncating before fstat. */
	descriptor = open(path, O_WRONLY | O_CREAT, 0666);
	if (descriptor < 0)
		return ed_editor_fail(editor, strerror(errno));

	/* Inspects the file type before any truncation or blocking. */
	error = fstat(descriptor, &information);
	if (error != 0) {
		saved = errno;
		(void)close(descriptor);
		errno = saved;
		return ed_editor_fail(editor, strerror(saved));
	}
	if (ed_interrupted() || ed_hungup()) {
		(void)close(descriptor);
		errno = EINTR;
		return -1;
	}
	regular = S_ISREG(information.st_mode);

	/* Truncates only a freshly opened non-appendable regular file. */
	fresh = 0;
	if (regular) {
		offset = lseek(descriptor, 0, SEEK_CUR);
		if (offset < 0) {
			error = -1;
		} else if (offset == 0) {
			flags = fcntl(descriptor, F_GETFL);
			if (flags < 0)
				error = -1;
			else if ((flags & O_APPEND) == 0)
				fresh = 1;
		}
	}

	/* Blocks termination signals while writing a regular file. */
	(void)sigemptyset(&blocked);
	if (regular) {
		(void)sigaddset(&blocked, SIGINT);
		(void)sigaddset(&blocked, SIGHUP);
		(void)sigaddset(&blocked, SIGTERM);
	}
	(void)sigprocmask(SIG_BLOCK, &blocked, &previous_mask);

	/* Turns broken pipes and size-limit excess into write errors. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &ignore, &previous_pipe);
	(void)sigaction(SIGXFSZ, &ignore, &previous_size);

	if (fresh)
		error = ftruncate(descriptor, 0);

	/* Writes every addressed line and newline while preserving embedded NULs. */
	bytes = 0;
	if (editor->buffer.count != 0 && first != 0) {
		for (line_no = first; error == 0 && line_no <= last; line_no++) {
			length = editor->buffer.lines[line_no - 1].length;
			error = command_write_all(descriptor,
						  editor->buffer.lines[line_no - 1].text,
						  length);
			if (error == 0)
				error = command_write_all(descriptor, "\n", 1);
			bytes += length + 1;
		}
	}

	/* Synchronizes regular-file writes; devices report EINVAL. */
	if (error == 0) {
		error = fsync(descriptor);
		if (error != 0 && errno == EINVAL)
			error = 0;
	}

	/* Closes the descriptor and captures any delayed write error. */
	saved = errno;
	closed = close(descriptor);
	if (closed != 0 && error == 0) {
		error = -1;
		saved = errno;
	}

	/* Restores signal dispositions and delivers any held signals. */
	(void)sigaction(SIGXFSZ, &previous_size, NULL);
	(void)sigaction(SIGPIPE, &previous_pipe, NULL);
	(void)sigprocmask(SIG_SETMASK, &previous_mask, NULL);

	/* Marks the buffer modified if anything failed after opening. */
	if (error != 0) {
		editor->modified = 1;
		errno = saved;
		return ed_editor_fail(editor, strerror(saved));
	}

	ed_print_byte_count(editor, bytes);

	/* Succeeded: all addressed bytes were written. */
	return 0;
}

/*
 * Executes a shell escape command (!cmd), expanding leading ! and unescaped %.
 */
int
ed_shell_command(
	struct ed_editor *editor,
	const char *raw)
{
	char *expanded;
	char *saved_copy;
	int was_expanded;

	/* Expands !! and unescaped % against remembered shell command and filename. */
	if (expand_shell_command(editor, raw, &expanded, &was_expanded) != 0)
		return -1;

	saved_copy = strdup(expanded);
	if (saved_copy == NULL) {
		free(expanded);
		return ed_editor_fail(editor, "out of memory");
	}
	free(editor->last_shell);
	editor->last_shell = saved_copy;

	/* Echoes the expanded command before running when expansion occurred. */
	if (was_expanded)
		puts(expanded);
	(void)fflush(stdout);

	ed_restore_default_signals();
	(void)system(expanded);
	ed_install_signals();
	free(expanded);

	if (!editor->silent)
		puts("!");

	/* Succeeded: shell command finished. */
	return 0;
}

/*
 * Writes a modified non-empty buffer to ed.hup (or $HOME/ed.hup) on SIGHUP/SIGTERM.
 */
void
ed_save_hup(
	const struct ed_editor *editor)
{
	int fd;
	const char *home;
	char path[1024];
	size_t index;
	size_t length;

	/* Saves only when modified and at least one line exists. */
	if (!editor->modified || editor->buffer.count == 0)
		return;

	/* Opens ed.hup in the current directory without following symbolic links. */
	fd = open("ed.hup", O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		home = getenv("HOME");
		if (home != NULL && home[0] != '\0') {
			if (snprintf(path, sizeof(path), "%s/ed.hup", home) < (int)sizeof(path))
				fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW, 0600);
		}
	}
	if (fd < 0)
		return;

	/* Writes every line by byte length so embedded NUL bytes survive. */
	for (index = 0; index < editor->buffer.count; index++) {
		length = editor->buffer.lines[index].length;
		if (command_write_all(fd, editor->buffer.lines[index].text, length) != 0)
			break;
		if (command_write_all(fd, "\n", 1) != 0)
			break;
	}
	(void)close(fd);
}

/* Reads all lines from stream into dest while preserving embedded NUL bytes. */
static int
read_stream_into_buffer(
	struct ed_editor *editor,
	FILE *stream,
	struct ed_buffer *dest,
	size_t *bytes_out)
{
	char *line;
	size_t capacity;
	size_t bytes;
	long length;
	int status;
	int read_error;

	(void)editor;
	line = NULL;
	capacity = 0;
	bytes = 0;
	status = 0;

	/* Reads each line with exact byte length and inserts it into dest. */
	while ((length = command_read_line(stream, &line, &capacity)) > 0) {
		bytes += (size_t)length;
		if (line[length - 1] == '\n')
			line[--length] = '\0';

		if (ed_buffer_insert(dest, dest->count, line, (size_t)length) != 0) {
			status = -1;
			break;
		}
	}

	read_error = ferror(stream);
	if (length < 0 || read_error != 0)
		status = -1;

	free(line);
	*bytes_out = bytes;

	/* Reports a read or insertion failure. */
	if (status != 0)
		return -1;

	/* Succeeded: entire stream read into dest. */
	return 0;
}

/* Expands leading ! and unescaped % in a !shell command string. */
static int
expand_shell_command(
	struct ed_editor *editor,
	const char *raw,
	char **expanded_out,
	int *was_expanded)
{
	struct ed_text_builder out;
	const char *cursor;

	memset(&out, 0, sizeof(out));
	*was_expanded = 0;
	cursor = raw;

	/* Expands a leading ! to the previous shell command. */
	if (*cursor == '!') {
		if (editor->last_shell == NULL) {
			errno = EINVAL;
			return ed_editor_fail(editor, "no previous command");
		}
		if (ed_builder_append(&out, editor->last_shell, strlen(editor->last_shell)) != 0) {
			free(out.text);
			return ed_editor_fail(editor, "out of memory");
		}
		cursor++;
		*was_expanded = 1;
	}

	/* Copies remaining bytes while expanding unescaped % to filename. */
	while (*cursor != '\0') {
		if (*cursor == '\\' && cursor[1] == '%') {
			if (ed_builder_append(&out, "%", 1) != 0) {
				free(out.text);
				return ed_editor_fail(editor, "out of memory");
			}
			cursor += 2;
		} else if (*cursor == '%') {
			if (editor->filename == NULL) {
				free(out.text);
				errno = EINVAL;
				return ed_editor_fail(editor, "no current filename");
			}
			if (ed_builder_append(&out, editor->filename, strlen(editor->filename)) != 0) {
				free(out.text);
				return ed_editor_fail(editor, "out of memory");
			}
			cursor++;
			*was_expanded = 1;
		} else {
			if (ed_builder_append(&out, cursor, 1) != 0) {
				free(out.text);
				return ed_editor_fail(editor, "out of memory");
			}
			cursor++;
		}
	}

	if (out.text == NULL)
		out.text = strdup("");
	if (out.text == NULL)
		return ed_editor_fail(editor, "out of memory");

	*expanded_out = out.text;

	/* Succeeded: shell command string expanded. */
	return 0;
}

/* Writes [first, last] to a pipe via popen without clearing editor->modified. */
static int
write_pipe(
	struct ed_editor *editor,
	const char *command,
	size_t first,
	size_t last)
{
	struct sigaction ignore;
	struct sigaction previous_pipe;
	FILE *pipe_stream;
	size_t line_no;
	size_t length;
	size_t bytes;
	int error;
	int saved;

	(void)fflush(stdout);

	/* Ignores SIGPIPE so a broken pipe becomes a write error. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	ed_restore_default_signals();
	(void)sigaction(SIGPIPE, &ignore, &previous_pipe);
	pipe_stream = popen(command, "w");
	ed_install_signals();
	(void)sigaction(SIGPIPE, &ignore, NULL);
	if (pipe_stream == NULL) {
		saved = errno;
		(void)sigaction(SIGPIPE, &previous_pipe, NULL);
		errno = saved;
		return ed_editor_fail(editor, strerror(saved));
	}

	/* Writes every addressed line including embedded NULs. */
	error = 0;
	bytes = 0;
	if (editor->buffer.count != 0 && first != 0) {
		for (line_no = first; error == 0 && line_no <= last; line_no++) {
			length = editor->buffer.lines[line_no - 1].length;
			if (length != 0 &&
			    fwrite(editor->buffer.lines[line_no - 1].text,
				   1,
				   length,
				   pipe_stream) != length)
				error = -1;
			if (error == 0 && fputc('\n', pipe_stream) == EOF)
				error = -1;
			bytes += length + 1;
		}
	}

	if (error == 0 && fflush(pipe_stream) != 0)
		error = -1;

	saved = errno;
	if (pclose(pipe_stream) < 0 && error == 0) {
		error = -1;
		saved = errno;
	}

	(void)sigaction(SIGPIPE, &previous_pipe, NULL);

	if (error != 0) {
		errno = saved;
		return ed_editor_fail(editor, strerror(saved));
	}

	ed_print_byte_count(editor, bytes);

	/* Succeeded: lines written to pipe without clearing modified. */
	return 0;
}
