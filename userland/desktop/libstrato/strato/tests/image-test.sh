#!/bin/sh
# Host tests for libpng's writer and StratoHAL's PNG/JPEG/WebP loaders.
# Run from the repository root:
#   sh userland/desktop/libstrato/strato/tests/image-test.sh

set -eu

work=build/tmp/image-test
inc=$work/include

mkdir -p "$work" "$inc/png" "$inc/zlib" "$inc/webp"

# Copy only the codec headers so glibc headers are not shadowed.
cp include/libc/png/*.h "$inc/png/"
cp include/libc/zlib/*.h "$inc/zlib/"
cp include/libc/webp/*.h "$inc/webp/"
cp include/libc/jpeglib.h "$inc/"

# Generate solid red, green, and blue PNG/JPEG/lossless-WebP samples.
for spec in "red:#ff0000" "green:#00ff00" "blue:#0000ff"; do
	name=${spec%%:*}
	color=${spec#*:}
	ffmpeg -loglevel error -y -f lavfi -i "color=c=$color:s=16x16,format=rgb24" -frames:v 1 \
		"$work/solid_${name}.png"
	ffmpeg -loglevel error -y -f lavfi -i "color=c=$color:s=16x16,format=rgb24" -frames:v 1 \
		-pix_fmt yuvj420p -q:v 2 "$work/solid_${name}.jpg"
	cwebp -quiet -lossless "$work/solid_${name}.png" -o "$work/solid_${name}.webp"
done

# Collect game PNG assets.
find userland/desktop/suika3/suika3/game -type f -name '*.png' | sort > "$work/game_pngs.txt"

# Compile and run the host test binary with warnings as errors.
cc -std=gnu17 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-DHAL_TARGET_ZEDBSD -DHAL_USE_OWN_PNG -DHAL_USE_OWN_JPEG -DHAL_USE_OWN_WEBP \
	-I"$inc" -Iuserland/desktop/libstrato/strato/include -I. \
	userland/base/libz/inflate.c \
	userland/base/libz/inflate-huffman.c \
	userland/base/libz/deflate.c \
	userland/base/libz/checksum.c \
	userland/desktop/libpng/read.c \
	userland/desktop/libpng/write.c \
	userland/desktop/libjpeg/error.c \
	userland/desktop/libjpeg/memory.c \
	userland/desktop/libjpeg/source.c \
	userland/desktop/libjpeg/marker.c \
	userland/desktop/libjpeg/huffman.c \
	userland/desktop/libjpeg/decompress.c \
	userland/desktop/libjpeg/parts/block_transform.c \
	userland/desktop/libjpeg/parts/band_scan.c \
	userland/desktop/libjpeg/parts/chroma_expand.c \
	userland/desktop/libjpeg/parts/color_convert.c \
	userland/desktop/libjpeg/parts/notice.c \
	userland/desktop/libjpeg/parts/stream_rules.c \
	userland/desktop/libjpeg/parts/code_table.c \
	userland/desktop/libjpeg/parts/entropy_scan.c \
	userland/desktop/libjpeg/parts/error_manager.c \
	userland/desktop/libjpeg/parts/byte_source.c \
	userland/desktop/libwebp/common.c \
	userland/desktop/libwebp/riff.c \
	userland/desktop/libwebp/lbits.c \
	userland/desktop/libwebp/prefix.c \
	userland/desktop/libwebp/vp8l-codes.c \
	userland/desktop/libwebp/vp8l-image.c \
	userland/desktop/libwebp/vp8l-transform.c \
	userland/desktop/libwebp/vp8l.c \
	userland/desktop/libwebp/alpha.c \
	userland/desktop/libwebp/bool.c \
	userland/desktop/libwebp/vp8-tables.c \
	userland/desktop/libwebp/vp8-header.c \
	userland/desktop/libwebp/vp8-modes.c \
	userland/desktop/libwebp/vp8-tokens.c \
	userland/desktop/libwebp/vp8-idct.c \
	userland/desktop/libwebp/vp8-predict.c \
	userland/desktop/libwebp/vp8-filter.c \
	userland/desktop/libwebp/vp8.c \
	userland/desktop/libwebp/output.c \
	userland/desktop/libwebp/decode.c \
	userland/desktop/libstrato/strato/src/image.c \
	userland/desktop/libstrato/strato/tests/image-test.c \
	-lm -o "$work/image-test"

"$work/image-test" "$work" "$work/game_pngs.txt"

# Verify writer outputs with pngtopnm.
for f in "$work"/writer_*.png "$work/hal_roundtrip.png"; do
	pngtopnm "$f" > /dev/null
done

echo "pngtopnm: PASS"
