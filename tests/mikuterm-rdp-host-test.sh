#!/bin/sh
#
# Builds and runs mikuterm's RDP host unit test (rdp/hosts, mikuterm.conf,
# rdp_tab view drawing/input/resize, h264sw decoder ops, and launch screen).
#
#   sh tests/mikuterm-rdp-host-test.sh OUTDIR
#
set -eu

root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:?usage: mikuterm-rdp-host-test.sh OUTDIR}
mkdir -p "$out/include" "$out/obj"
out=$(cd "$out" && pwd)
cc=${HOST_CC:-cc}

for name in crypto ssl keiland truetype; do
	ln -sfn "$root/include/libc/$name" "$out/include/$name"
done
ln -sfn "$root/include/uapi" "$out/include/uapi"

list() {
	awk -v name="$2" '$1 == name && $2 == ":=" { take = 1 }
		take { print; if ($0 !~ /\\$/) exit }' "$root/$1" | grep -o 'userland/[^ \\]*\.c'
}

h264_sources=""
for file in $(list userland/desktop/libmedia/sources.mk LIBMEDIA_SOURCES); do
	case "$file" in
	*/h264sw-backend.c|*/h264sw-enc.c|*/h264sw-gpu.c|*/h264sw-gpu-vulkan.c)
		continue
		;;
	*/h264sw-*.c|*/vcodec-bitreader.c|*/vcodec-nal.c|*/vcodec-cabac.c|*/bits.c)
		h264_sources="$h264_sources $file"
		;;
	esac
done
h264_sources="$h264_sources userland/desktop/libmedia/media-os-posix.c"

objects=""
for file in $h264_sources; do
	o=$out/obj/media-$(basename "$file" .c).o
	"$cc" -std=gnu11 -O1 -g -w -D_GNU_SOURCE -fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -I"$root/userland/desktop/libmedia" \
		-c "$root/$file" -o "$o"
	objects="$objects $o"
done

common="apps/terminal/common/conf.c
apps/terminal/common/launch.c
apps/terminal/common/rdp-hosts.c
apps/terminal/common/rdp-tab.c
apps/terminal/common/rdp-h264sw.c
apps/terminal/linux/folder.c
userland/desktop/libkeiland/platform/socket-posix.c
userland/desktop/libkeiland/platform/thread-posix.c
tests/mikuterm-rdp-host-test.c"

for file in $common; do
	o=$out/obj/term-$(basename "$file" .c).o
	"$cc" -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-format-truncation \
		-D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_GNU_SOURCE \
		-DMIKUTERM_HAVE_WSL=0 -D_stricmp=strcasecmp \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$out/include" -I"$root" -I"$root/apps/terminal/common" \
		-I"$root/userland/desktop/libkeiland" -I"$root/userland/desktop/libmedia" \
		-c "$root/$file" -o "$o"
	objects="$objects $o"
done

# shellcheck disable=SC2086
"$cc" -fsanitize=address,undefined -o "$out/mikuterm-rdp-host-test" $objects -lpthread

status=0
timeout 60 "$out/mikuterm-rdp-host-test" || status=$?
if [ $status -ne 0 ]; then
	echo "mikuterm-rdp: FAIL (1)"
	exit 1
fi
echo "mikuterm-rdp: PASS"
