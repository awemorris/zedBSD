# The source list of suika3, read by its Makefile and userland/desktop/suika3/Makefile.linux.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
SUIKA3_DIR := userland/desktop/suika3/suika3

SUIKA3_SOURCES := \
	$(SUIKA3_DIR)/src/anime.c \
	$(SUIKA3_DIR)/src/api.c \
	$(SUIKA3_DIR)/src/conf.c \
	$(SUIKA3_DIR)/src/game.c \
	$(SUIKA3_DIR)/src/gui.c \
	$(SUIKA3_DIR)/src/hal.c \
	$(SUIKA3_DIR)/src/history.c \
	$(SUIKA3_DIR)/src/image.c \
	$(SUIKA3_DIR)/src/mixer.c \
	$(SUIKA3_DIR)/src/save.c \
	$(SUIKA3_DIR)/src/seen.c \
	$(SUIKA3_DIR)/src/stage.c \
	$(SUIKA3_DIR)/src/sysbtn.c \
	$(SUIKA3_DIR)/src/tag.c \
	$(SUIKA3_DIR)/src/text.c \
	$(SUIKA3_DIR)/src/vars.c \
	$(SUIKA3_DIR)/src/cmd.c \
	$(SUIKA3_DIR)/src/cmd_anime.c \
	$(SUIKA3_DIR)/src/cmd_bg.c \
	$(SUIKA3_DIR)/src/cmd_bgm.c \
	$(SUIKA3_DIR)/src/cmd_callmacro.c \
	$(SUIKA3_DIR)/src/cmd_ch.c \
	$(SUIKA3_DIR)/src/cmd_chapter.c \
	$(SUIKA3_DIR)/src/cmd_choose.c \
	$(SUIKA3_DIR)/src/cmd_click.c \
	$(SUIKA3_DIR)/src/cmd_config.c \
	$(SUIKA3_DIR)/src/cmd_defmacro.c \
	$(SUIKA3_DIR)/src/cmd_else.c \
	$(SUIKA3_DIR)/src/cmd_elseif.c \
	$(SUIKA3_DIR)/src/cmd_endif.c \
	$(SUIKA3_DIR)/src/cmd_endmacro.c \
	$(SUIKA3_DIR)/src/cmd_goto.c \
	$(SUIKA3_DIR)/src/cmd_gui.c \
	$(SUIKA3_DIR)/src/cmd_if.c \
	$(SUIKA3_DIR)/src/cmd_label.c \
	$(SUIKA3_DIR)/src/cmd_layer.c \
	$(SUIKA3_DIR)/src/cmd_load.c \
	$(SUIKA3_DIR)/src/cmd_move.c \
	$(SUIKA3_DIR)/src/cmd_pencil.c \
	$(SUIKA3_DIR)/src/cmd_returnmacro.c \
	$(SUIKA3_DIR)/src/cmd_se.c \
	$(SUIKA3_DIR)/src/cmd_set.c \
	$(SUIKA3_DIR)/src/cmd_skip.c \
	$(SUIKA3_DIR)/src/cmd_text.c \
	$(SUIKA3_DIR)/src/cmd_video.c \
	$(SUIKA3_DIR)/src/cmd_volume.c \
	$(SUIKA3_DIR)/src/cmd_wait.c \
	$(SUIKA3_DIR)/src/library.c \
	$(SUIKA3_DIR)/src/translation.c

SUIKA3_DEFINES := -DS3_USE_JIT -DPF_USE_JIT -DNOCT_USE_JIT -DS3_USE_TRANSLATION
