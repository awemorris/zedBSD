/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "login.h"

#include <string.h>

void
confirm_login_start(
	struct confirm_login *login,
	int graphical)
{
	memset(login, 0, sizeof(*login));
	login->graphical = graphical;
}

int
confirm_login_reached(
	struct confirm_login *login,
	long long now_ms)
{
	(void)login;
	(void)now_ms;
	return 0;
}
