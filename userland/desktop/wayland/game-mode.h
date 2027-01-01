/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The game mode (game-mode.c): while the window on top is fullscreen and its
 * content type is a game's, the screen's edges and the input are its own, and
 * nothing but it and the compositor's own screens and dialogs is shown.
 */

#ifndef KWL_GAME_MODE_H
#define KWL_GAME_MODE_H

#include "glass.h"

struct kwl_object *kwl_game_mode_window(struct kwl_server *server);
int kwl_game_mode_on(struct kwl_server *server);
int kwl_game_mode_edges_off(struct kwl_server *server);
int kwl_game_mode_covered(struct kwl_server *server);
void kwl_game_mode_tick(struct kwl_server *server);

#endif
