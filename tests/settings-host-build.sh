#!/bin/sh
# Builds Settings' self-contained host test renderer (settings-render) into
# OUTDIR, without Wayland or Vulkan.
#
#   sh tests/settings-host-build.sh OUTDIR [EXTRA_STUB.c ...]
#
# Environment:
#   CC            C compiler (default: cc)
#   SANITIZE      set to e.g. "address,undefined" to enable sanitizers
#   EXTRA_CFLAGS  additional flags for Settings sources (e.g. -DKEILAND_DATADIR=...)
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
if [ $# -lt 1 ]; then
	echo "usage: sh $0 OUTDIR [EXTRA_STUB.c ...]" >&2
	exit 2
fi
out="$1"
shift
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
mkdir -p "$out/obj" "$out/include/truetype" "$out/include/keiland"
out="$(cd "$out" && pwd -P)"

ln -sfn "$top/include/libc/truetype/truetype.h" "$out/include/truetype/truetype.h"
for h in "$top/include/libc/keiland/"keiland*.h; do
	ln -sfn "$h" "$out/include/keiland/$(basename "$h")"
done
for n in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$top/include/libc/$n" "$out/include/$n"
done

cc=${CC:-cc}
san=""
if [ -n "${SANITIZE:-}" ]; then
	san="-fsanitize=$SANITIZE -fno-sanitize-recover=all"
fi

src=userland/desktop/settings
kl=userland/desktop/libkeiland
objects=""

compile() {
	prefix=$1
	opts=$2
	shift 2
	for file in "$@"; do
		[ -f "$file" ] || continue
		obj="$out/obj/$prefix-$(basename "$file" .c).o"
		"$cc" $opts $san -c "$file" -o "$obj"
		objects="$objects $obj"
	done
}

compile tt "-O1 -g -w -I$out/include -I. -Iuserland/desktop/libtruetype" userland/desktop/libtruetype/*.c

ui="-O1 -g -Wall -Werror -D_GNU_SOURCE -I$out/include -I. -I$kl/ui"
compile ui "$ui" \
	$kl/ui/canvas.c $kl/ui/text.c $kl/ui/icons.c $kl/ui/icons-line.c \
	userland/desktop/picture/color-glyph.c userland/desktop/artwork/mark.c \
	$kl/ui/ui.c $kl/ui/field.c $kl/ui/input.c $kl/ui/theme.c $kl/ui/scroll.c \
	$kl/ui/text-touch.c $kl/ui/text-bar.c $kl/ui/text-select.c $kl/ui/scroll-bar.c \
	$kl/gesture.c $kl/motion.c $kl/ui/widgets.c $kl/ui/cards.c

base="-O1 -g -Wall -Werror -D_GNU_SOURCE -I$out/include -I. -I$kl"
compile kl "$base" \
	$kl/settings-cache.c $kl/settings-app.c $kl/translate-follow.c $kl/translate.c \
	$kl/scroll.c $kl/scroll-pad.c $kl/recent.c userland/desktop/settings-keys/settings-keys.c
compile thr "$base -std=gnu17" $kl/platform/thread-posix.c
compile ol "-O1 -g -std=gnu11 -Wall -Werror -D_GNU_SOURCE -I$out/include -I. -include tests/accountd-peer-host.h" \
	userland/desktop/libonline/control.c userland/desktop/libonline/words.c userland/desktop/libonline/detail.c
compile oljson "-O1 -g -std=gnu11 -Wall -Werror -D_GNU_SOURCE -I$out/include -I." userland/desktop/libonline/json.c
compile mjson "-O1 -g -std=gnu11 -Wall -Werror -D_GNU_SOURCE -I$out/include -I." userland/desktop/mediastorage/json.c
compile pic "$base" \
	userland/base/libz/inflate.c userland/base/libz/inflate-huffman.c userland/base/libz/checksum.c \
	userland/desktop/libpng/read.c \
	userland/desktop/libjpeg/*.c userland/desktop/libjpeg/parts/*.c \
	userland/desktop/picture/wallpaper.c

se_flags="-O1 -g -std=gnu89 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-format-truncation -D_GNU_SOURCE -I$out/include -I$src -I. ${EXTRA_CFLAGS:-}"
for file in $src/*.c; do
	case $(basename "$file") in
	main.c|window.c|present.c|menu.c|titlebar.c|glass.c|network.c|cloud-sync-none.c|cloud-leave-none.c|cloud-files-none.c) continue ;;
	esac
	compile se "$se_flags" "$file"
done

compile ow "$base ${EXTRA_CFLAGS:-}" userland/desktop/open-with/open-with.c

host_flags="-O1 -g -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -D_GNU_SOURCE -I$out/include -I$src -I$kl -I."
compile host "$host_flags" tests/settings-host-render.c tests/settings-host-stubs.c
for stub in "$@"; do
	compile extra "$host_flags" "$stub"
done

"$cc" $san -o "$out/settings-render" $objects -lm -pthread
echo "built $out/settings-render"
