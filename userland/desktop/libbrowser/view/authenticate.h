/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Copies of the records of the program's authenticators and of its file chooser (browser.h), for a view of its own
 * threads, which hands a request to the program's thread and an answer to the view's: each copy is one allocation,
 * which free lets go.
 */

#ifndef VIEW_AUTHENTICATE_H
#define VIEW_AUTHENTICATE_H

#include <browser/browser.h>

struct browser_authenticator_request *view_authenticator_request_copy(const struct browser_authenticator_request *request);
struct browser_authenticator_result *view_authenticator_result_copy(const struct browser_authenticator_result *result);
struct browser_file_request *view_file_request_copy(const struct browser_file_request *request);
const char **view_file_paths_copy(const char *const *paths, size_t count);

#endif
