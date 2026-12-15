/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The templates of NLSPATH, which catopen and the gettext family share: how a
 * template is expanded into a pathname, and the walk over the templates of a
 * value.
 */

#ifndef KERN_LIBC_NLSPATH_H
#define KERN_LIBC_NLSPATH_H

#include <stddef.h>

/*
 * Expands one template of NLSPATH into a pathname.
 *
 * template is the template (length bytes, not ended by a null byte; length 0
 * stands for "%N", as an empty template does in XBD 8.2).  name is the value
 * of %N: the name given to catopen, or the text domain of the gettext family.
 * locale is the locale name of %L, or NULL when no locale is defined; a name
 * that holds a '/', or whose language part is empty (an empty name, or one
 * that starts with '_', '.' or '@'), is taken as no locale.  %l, %t and %c
 * are the language, territory and codeset of that name, without their '_'
 * and '.', and are empty when the name has no such part; only a '_' or '.'
 * before the first '@' counts.  %% is one '%'; any other '%' and the
 * character after it, and a '%' that ends the template, are copied as they
 * are.  Neither name nor locale is checked further.
 *
 * Stores the pathname, ended by a null byte, in result (capacity bytes, at
 * least 1) and returns 1.  Returns 0, with result not usable, when the
 * pathname does not fit.  Never reads or writes outside the given lengths.
 *
 * POSIX.1-2024 XBD 8.2 (NLSPATH).
 */
int __zed_nlspath_expand(char *result, size_t capacity, const char *template,
			 size_t length, const char *name, const char *locale);

/*
 * Offers the pathname of each template of an NLSPATH value in turn.
 *
 * templates is the value: templates separated by ':', an empty one (at the
 * start, at the end or between two ':') being "%N".  name and locale are as
 * for __zed_nlspath_expand.  For each template whose pathname fits PATH_MAX,
 * try_path is called with the pathname and context; a template that does not
 * fit is passed over.  The walk stops when try_path returns non-zero.
 *
 * Returns what try_path returned when it stopped the walk, or 0 when every
 * template was offered.  templates must not be NULL; an empty value is one
 * empty template.  The caller decides whether an empty or absent value is
 * used at all (XSH gettext skips an empty NLSPATH, XSH catopen does not).
 *
 * POSIX.1-2024 XBD 8.2 (NLSPATH), XSH catopen, XSH gettext.
 */
int __zed_nlspath_search(const char *templates, const char *name,
			 const char *locale,
			 int (*try_path)(const char *path, void *context),
			 void *context);

#endif
