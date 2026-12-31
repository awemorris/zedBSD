#!/bin/sh
# Builds and runs tests/gpu-video-profile-list-host-test.c once for the video
# source of each GPU driver, with ASan and UBSan.
#
#   sh tests/gpu-video-profile-list-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/gpu-video-profile-list}
mkdir -p "$out" build/tmp || exit 1
export TMPDIR="$PWD/build/tmp"
failed=0

# run NAME SOURCE H265 PREFIX CHAIN SETUP [MORE...]: builds and runs the test of one source, linked with the others named.
run() {
	name=$1 source=$2 h265=$3 prefix=$4 chain=$5 setup=$6
	shift 6
	"${CC:-clang}" -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	    -Wno-unused-function -Wno-unused-parameter -Wno-unused-const-variable \
	    -ffunction-sections -fdata-sections -Wl,--gc-sections \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DKERN_USER_ABI_LP64 -DCONFIG_DRIVER_RPI5_GPU=1 \
	    -DTEST_NAME="\"$name\"" -DTEST_SOURCE="\"$source\"" -DTEST_H265="$h265" \
	    -DTEST_READ_CHAIN="${prefix}read_chain" -DTEST_CHAIN_FREE="${prefix}chain_free" \
	    -DTEST_CHAIN="$chain" -D"TEST_SETUP(chain)=$setup" \
	    -I. -Iinclude -Isrc -idirafter include/libc \
	    tests/gpu-video-profile-list-host-test.c \
	    src/drivers/gpu/i915/vk/vk-codec.c "$@" \
	    -o "$out/$name" || { echo "$name: FAIL (build)"; failed=1; return; }
	ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/$name" || failed=1
}

# The parsers the drivers keep in sources of their own.
i915="src/drivers/gpu/i915/vk/vk-video-h265.c src/drivers/gpu/video/vp9-picture.c"
vp9="src/drivers/gpu/video/vp9-picture.c"
powervr="src/drivers/gpu/powervr/vk/vk-video-h265.c"

run i915 src/drivers/gpu/i915/vk/vk-video.c 0 i915_video_ i915_video_chain '(void)chain' $i915
run i915-h265 src/drivers/gpu/i915/vk/vk-video.c 1 i915_video_ i915_video_chain '(void)chain' $i915
run amdrdna src/drivers/gpu/amdrdna/vk/vk-resource.c 0 video_ video_chain '(void)chain' $vp9
run amdrdna-h265 src/drivers/gpu/amdrdna/vk/vk-resource.c 1 video_ video_chain '(void)chain' $vp9
run nvrtx src/drivers/gpu/nvrtx/vk/vk-video.c 0 video_ video_chain '(void)chain' $vp9
run nvrtx-h265 src/drivers/gpu/nvrtx/vk/vk-video.c 1 video_ video_chain '(void)chain' $vp9
run powervr src/drivers/gpu/powervr/vk/vk-video.c 0 video_ video_chain '(chain)->operations = ~0U' $powervr
run powervr-h265 src/drivers/gpu/powervr/vk/vk-video.c 1 video_ video_chain '(chain)->operations = ~0U' $powervr
run videocore src/drivers/gpu/videocore/vk/vulkan-video.c 0 '' video_chain '(void)chain'
run videocore-hevc src/drivers/gpu/videocore/vk/vulkan-video-hevc.c 1 '' video_chain '(void)chain'

[ "$failed" -eq 0 ] || { echo "gpu-video-profile-list: FAIL"; exit 1; }
echo "gpu-video-profile-list: PASS"
