# Builds keiland-preview as a static program that confines itself with seccomp,
# for the tests of --view and of what reads its output.  Read from a test run
# at the top of the tree:
#   . tests/preview-view-helper.sh
#   preview_view_helper OUT PROGRAM ROOT [FLAG...]
# ROOT is "." for the tree's preview, picture and exif sources, or a directory
# that holds another revision's; the libraries are always the tree's.  The
# last line of a failed build's log is in OUT/build.log.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

preview_view_helper()
{
	helper_out=$1
	helper_program=$2
	helper_root=$3
	shift 3

	# The C library's digests, which libpdf calls.
	if [ ! -f build/browser-linux/lib/libkeiland-compat.a ]; then
		make -f apps/browser/linux/Makefile -j3 CC=clang build/browser-linux/lib/libkeiland-compat.a > "$helper_out/build.log" 2>&1 || return 1
	fi

	# The tree's library headers, without the rest of its C library's.
	mkdir -p "$helper_out/include" || return 1
	for helper_name in png zlib gif_lib.h jpeglib.h jconfig.h jmorecfg.h jerror.h pdf.h truetype md5.h sha2.h; do
		[ ! -e "include/libc/$helper_name" ] || ln -sfn "$(pwd -P)/include/libc/$helper_name" "$helper_out/include/$helper_name"
	done

	# The program's sources; another revision may not have --view's.
	helper_preview=$helper_root/userland/desktop/preview
	helper_view=
	if [ -f "$helper_preview/view-make.c" ]; then
		helper_view="$helper_preview/view.c $helper_preview/view-make.c"
	fi
	if [ -f "$helper_preview/view-gif.c" ]; then
		helper_view="$helper_view $helper_preview/view-gif.c"
	fi

	# One static program, as the confinement allows no loader.
	${CLANG:-clang} -std=gnu17 -D_GNU_SOURCE -O2 -DPDF_FONT_FILES=0 -DKEILAND_DATADIR='"/usr/share"' "$@" \
	    -I"$helper_root" -I. -Iapps/keiland/include -I"$helper_out/include" \
	    "$helper_preview/main.c" "$helper_preview/make.c" "$helper_preview/decode.c" "$helper_preview/scale.c" \
	    "$helper_preview/fonts.c" "$helper_preview/info.c" "$helper_preview/linux/confine.c" $helper_view \
	    "$helper_root/userland/desktop/picture/picture.c" "$helper_root/userland/desktop/photos/exif.c" \
	    userland/desktop/libpdf/*.c userland/desktop/libtruetype/*.c userland/desktop/libpng/*.c \
	    userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c userland/desktop/libgif/*.c \
	    userland/base/libz/*.c build/browser-linux/lib/libkeiland-compat.a -lm -static \
	    -o "$helper_program" 2> "$helper_out/build.log" || return 1
	return 0
}
