/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The application indicators (kl_app_indicator_manager_v1): the pictures,
 * titles and menus applications put in the system bar, kept by
 * app-indicator.c.  The bar reads the shown ones with kwl_app_indicators.
 */

#ifndef KWL_APP_INDICATOR_H
#define KWL_APP_INDICATOR_H

#include "kwl.h"
#include "userland/desktop/libkeiland/app-indicator/kl-app-indicator-protocol.h"

#define KWL_APP_INDICATORS		32U	/* of every client together */
#define KWL_APP_INDICATORS_CLIENT	4U
#define KWL_APP_INDICATOR_COMMIT_MS	100U

/*
 * One indicator as it is shown: its object, and the values its last commit
 * gave.  It lives as long as the object.
 */
struct kwl_app_indicator {
	struct kwl_object *object;
	struct kwl_object *menu;	/* what a press opens, or NULL */
	uint32_t serial;		/* changes when the shape does; never 0 once shown */
	unsigned attention;
	char app_id[KL_APP_INDICATOR_WIRE_APP_ID_MAX + 1U];
	char title[KL_APP_INDICATOR_WIRE_TITLE_MAX + 1U];
	uint8_t shape[KL_APP_INDICATOR_WIRE_SHAPE_BYTES];
};

int kwl_app_indicator_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
void kwl_app_indicator_object_gone(struct kwl_object *object);
void kwl_app_indicator_tick(struct kwl_server *server, uint64_t now);

/* The shown indicators in the order they were made; the pointers live until the next request or tick. */
unsigned kwl_app_indicators(const struct kwl_app_indicator **list, unsigned capacity);
const struct kwl_app_indicator *kwl_app_indicator_of(const struct kwl_object *object);	/* NULL: not shown */
void kwl_app_indicator_pressed(struct kwl_object *object);	/* tells the client; the serial is the server's next */

#endif
