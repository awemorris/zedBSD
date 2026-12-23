/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the browser's diagnostic lines say of the pages (log.c): the lines go
 * into the session's log, which every program of the user can read, and a
 * page's console, title, names and a URL's query may hold what the user
 * typed.  So by default they are said only by their lengths, a URL by its
 * scheme and host (a file's and about's path too), and a console line by its
 * kind of error, the host and line of its place and its length.
 * KL_LOG_TEXT=1 in the environment, or a script of input
 * (BROWSER_AUTOPILOT), writes them whole.
 */

#ifndef KEILAND_BROWSER_SHELL_LOG_H
#define KEILAND_BROWSER_SHELL_LOG_H

#include <stddef.h>

/* The room of what stands for a text: "<18446744073709551615>" and its end. */
#define SHELL_LOG_TEXT_ROOM	32U

/* The room of what stands for a URL: its scheme, a host, 512 bytes of a file's path and the lengths of the rest. */
#define SHELL_LOG_URL_ROOM	900U

/* The room of what stands for a console line: its kind, its place's host and line, and its length. */
#define SHELL_LOG_CONSOLE_ROOM	384U

/*
 * Says once at the program's start whether the lines hide the texts; a run
 * driven by a script of input (scripted) writes them whole.  A program that
 * does not call it follows the environment alone.
 */
void shell_log_open(int scripted);

/* Tells whether the lines write the texts whole. */
int shell_log_shown(void);

/*
 * What a line says of a text: the text when the lines write texts whole,
 * else its length in bytes as "<6>", written into room
 * (SHELL_LOG_TEXT_ROOM bytes).  NULL is the empty text.
 */
const char *shell_log_text(char *room, const char *text);

/*
 * What a line says of a URL: the URL when the lines write texts whole, else,
 * for http and https, its scheme, host, the path's '/' and the length of the
 * rest of the path, as "https://example.com/<20>?<8>" (a site's path may be a
 * secret link); for file and about its path (512 bytes of it, the rest by
 * length); user information, query and fragment by their lengths; and for
 * another scheme only the scheme and the length of the rest.  A text with no
 * scheme is said by its length.  room is SHELL_LOG_URL_ROOM bytes; NULL is
 * the empty URL.
 */
const char *shell_log_url(char *room, const char *url);

/*
 * What a line that says why a page did not load says of its location: the
 * location when the lines write texts whole, else only the origin of an http
 * or https URL, the URL as shell_log_url says it for file and about, and the
 * path of a file named without a scheme (unless it holds a '?' or '#').
 * room is SHELL_LOG_URL_ROOM bytes; NULL is the empty location.
 */
const char *shell_log_origin(char *room, const char *url);

/*
 * What a line says of a page's console line of length bytes when the texts
 * are hidden: "kind=TypeError at=example.com:12 <34>", the kind (a known
 * name, or "other" for an error of another) and the place only when the line
 * says them ("?" for a place whose host holds other bytes than a host's),
 * written into room (SHELL_LOG_CONSOLE_ROOM bytes).
 */
const char *shell_log_console(char *room, const char *text, size_t length);

#endif
