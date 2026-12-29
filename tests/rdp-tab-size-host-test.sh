#!/bin/sh
#
# Builds and runs the host test for display dimension checks in mikuterm's
# RDP tab and software decoder wrapper under ASan and UBSan.
#
#   sh tests/rdp-tab-size-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: rdp-tab-size-host-test.sh OUTDIR}
mkdir -p "$out/include"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}
for name in crypto ssl keiland truetype; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"

h264=$(awk -v name=LIBMEDIA_SOURCES '$1 == name && $2 == ":=" { take = 1 }
	take { print; if ($0 !~ /\\$/) exit }' "$root/userland/desktop/libmedia/sources.mk" |
	grep -o 'userland/[^ \\]*\.c' |
	grep -E '/(h264sw-|vcodec-bitreader|vcodec-nal|vcodec-cabac|bits\.c)' |
	grep -vE '/(h264sw-backend|h264sw-enc|h264sw-gpu|h264sw-gpu-vulkan)\.c$')

mkdir -p "$out/obj"
objects=""
for file in $h264 userland/desktop/libmedia/media-os-posix.c; do
	o=$out/obj/media-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

for file in apps/terminal/common/rdp-tab.c apps/terminal/common/rdp-h264sw.c \
	userland/desktop/libkeiland/platform/thread-posix.c \
	userland/desktop/libkeiland/platform/socket-posix.c \
	tests/rdp-tab-size-host-test.c; do
	o=$out/obj/tab-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -I"$root/userland/desktop/libkeiland" \
		-I"$root/apps/terminal/common" -c "$root/$file" -o "$o"
	objects="$objects $o"
done

# shellcheck disable=SC2086
"$cc" -fsanitize=address,undefined -o "$out/rdp-tab-size-host-test" $objects -lpthread -lm

timeout 60 "$out/rdp-tab-size-host-test"
