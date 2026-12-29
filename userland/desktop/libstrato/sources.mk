# The source list of libstrato, read by its Makefile and userland/desktop/suika3/Makefile.linux.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
LIBSTRATO_DIR := userland/desktop/libstrato/strato
LIBSTRATO_SOURCES := $(LIBSTRATO_DIR)/src/image.c \
	$(LIBSTRATO_DIR)/src/glyph.c \
	$(LIBSTRATO_DIR)/src/fontstroke.c \
	$(LIBSTRATO_DIR)/src/wave.c \
	$(LIBSTRATO_DIR)/src/vorbis/bits.c \
	$(LIBSTRATO_DIR)/src/vorbis/ogg.c \
	$(LIBSTRATO_DIR)/src/vorbis/codebook.c \
	$(LIBSTRATO_DIR)/src/vorbis/floor.c \
	$(LIBSTRATO_DIR)/src/vorbis/mdct.c \
	$(LIBSTRATO_DIR)/src/vorbis/residue.c \
	$(LIBSTRATO_DIR)/src/vorbis/setup.c \
	$(LIBSTRATO_DIR)/src/vorbis/vorbis.c \
	$(LIBSTRATO_DIR)/src/stdfile.c \
	$(LIBSTRATO_DIR)/src/klmain.c \
	$(LIBSTRATO_DIR)/src/klsound.c \
	$(LIBSTRATO_DIR)/src/vkrender.c \
	$(LIBSTRATO_DIR)/src/vkdraw.c
# The tree's own branches are taken instead of the outside libraries' ones.
LIBSTRATO_DEFINES := -DHAL_USE_OWN_PNG -DHAL_USE_OWN_JPEG -DHAL_USE_OWN_WEBP -DHAL_USE_OWN_VORBIS -DHAL_USE_OWN_FONT
