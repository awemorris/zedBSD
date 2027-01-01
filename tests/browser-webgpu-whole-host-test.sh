#!/bin/sh
# Checks WebGPU on lavapipe with long random pages of the device layer and the
# Vulkan code, many runs at once, and an image blurred and read back, with
# AddressSanitizer, UndefinedBehaviorSanitizer, the leak checker and the
# Khronos validation layer with its synchronization checks, whose messages have
# to be none.
# With --tsan the same checks run under ThreadSanitizer, whose reports have to be none.
# With --seed N only the random pages of seed N run; with --first N the random
# pages begin at seed N.
# Last line: browser-webgpu-whole-host-test: PASS, NOT RUN (no lavapipe or no layer) or FAIL.
#   sh tests/browser-webgpu-whole-host-test.sh [--tsan] [--seed N | --first N]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
root=$(pwd)
name=browser-webgpu-whole-host-test
sanitize="-fsanitize=address,undefined -fno-sanitize-recover=all"
tsan=""
if [ "${1:-}" = "--tsan" ]; then
	sanitize="-fsanitize=thread"
	tsan=1
	shift
fi
work=$root/build/tmp/$name
mkdir -p "$work" || { echo "$name: FAIL (mkdir)"; exit 1; }

# The test and its libraries keep their caches in the work directory, not in the user's home.
HOME=$work/home
XDG_DATA_HOME=$HOME/data
XDG_CONFIG_HOME=$HOME/config
XDG_CACHE_HOME=$HOME/cache
XDG_RUNTIME_DIR=$HOME/run
mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$XDG_RUNTIME_DIR" || { echo "$name: FAIL (mkdir)"; exit 1; }
chmod 700 "$XDG_RUNTIME_DIR" || { echo "$name: FAIL (chmod)"; exit 1; }
export HOME XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_RUNTIME_DIR

icd=/usr/share/vulkan/icd.d/lvp_icd.json
layer=/usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json
if [ ! -f "$icd" ]; then
	echo "$name: NOT RUN"
	exit 0
fi
if [ ! -f "$layer" ]; then
	echo "$name: NOT RUN"
	exit 0
fi

cc=${CC:-clang}
directory=userland/desktop/libbrowser
includes="-I. -I$directory -Itests -Iapps/keiland/include"
cflags="-std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -fno-omit-frame-pointer $sanitize"

# The sources under test and what they link, one a line.
sources="
tests/browser-webgpu-whole-test.c
tests/browser-webgpu-whole-model.c
$directory/webgpu/binder.c
$directory/webgpu/buffer.c
$directory/webgpu/client.c
$directory/webgpu/client-buffer.c
$directory/webgpu/compute-pass.c
$directory/webgpu/render-attachment.c
$directory/webgpu/render-pass.c
$directory/webgpu/draw.c
$directory/webgpu/bundle.c
$directory/webgpu/compute-pipeline.c
$directory/webgpu/render-pipeline.c
$directory/webgpu/layout-default.c
$directory/webgpu/stage.c
$directory/webgpu/device.c
$directory/webgpu/dispatch.c
$directory/webgpu/error.c
$directory/webgpu/layout-object.c
$directory/webgpu/layout-shape.c
$directory/webgpu/object.c
$directory/webgpu/session.c
$directory/webgpu/stream.c
$directory/webgpu/usage.c
$directory/webgpu/wait.c
$directory/webgpu/run.c
$directory/webgpu/run-barrier.c
$directory/webgpu/run-buffer.c
$directory/webgpu/run-sampler.c
$directory/webgpu/run-copy.c
$directory/webgpu/run-texture.c
$directory/webgpu/run-write.c
$directory/base/hash.c
$directory/webgpu/module.c
$directory/webgpu/module-needs.c
$directory/webgpu/group.c
$directory/webgpu/group-uses.c
$directory/webgpu/texture.c
$directory/webgpu/texture-object.c
$directory/webgpu/sampler.c
$directory/webgpu/encoder.c
$directory/webgpu/copy-buffer.c
$directory/webgpu/copy-query.c
$directory/webgpu/copy-texture.c
$directory/webgpu/write-texture.c
$directory/webgpu/submit.c
$directory/webgpu/set-form.c
$directory/webgpu/target.c
$directory/webgpu/vertex.c
$directory/wgsl/lexer.c
$directory/wgsl/number.c
$directory/wgsl/template.c
$directory/wgsl/tree.c
$directory/wgsl/parse.c
$directory/wgsl/parse-expression.c
$directory/wgsl/parse-statement.c
$directory/wgsl/names.c
$directory/wgsl/symbols.c
$directory/wgsl/predeclared.c
$directory/wgsl/type.c
$directory/wgsl/layout.c
$directory/wgsl/declare.c
$directory/wgsl/type-name.c
$directory/wgsl/constant.c
$directory/wgsl/expression.c
$directory/wgsl/operator.c
$directory/wgsl/call.c
$directory/wgsl/construct.c
$directory/wgsl/access.c
$directory/wgsl/statement.c
$directory/wgsl/value.c
$directory/wgsl/scalar.c
$directory/wgsl/half.c
$directory/wgsl/builtin.c
$directory/wgsl/builtin-texture.c
$directory/wgsl/evaluate.c
$directory/wgsl/evaluate-math.c
$directory/wgsl/evaluate-pack.c
$directory/wgsl/validate.c
$directory/wgsl/flow.c
$directory/wgsl/attribute.c
$directory/wgsl/attribute-io.c
$directory/wgsl/entry.c
$directory/wgsl/uses.c
$directory/wgsl/shader-stage.c
$directory/wgsl/memory.c
$directory/wgsl/handles.c
$directory/wgsl/uniform.c
$directory/wgsl/uniform-expression.c
$directory/wgsl/uniform-statement.c
$directory/wgsl/uniform-join.c
$directory/wgsl/emit.c
$directory/wgsl/emit-type.c
$directory/wgsl/emit-stage.c
$directory/wgsl/emit-expression.c
$directory/wgsl/emit-operator.c
$directory/wgsl/override.c
$directory/wgsl/emit-builtin.c
$directory/wgsl/emit-pack.c
$directory/wgsl/emit-convert.c
$directory/wgsl/emit-effect.c
$directory/wgsl/emit-statement.c
$directory/wgsl/emit-call.c
$directory/wgsl/emit-flow.c
$directory/wgsl/emit-path.c
$directory/wgsl/emit-memory.c
$directory/wgsl/emit-resource.c
$directory/wgsl/emit-sync.c
$directory/wgsl/emit-sample.c
$directory/wgsl/emit-texel.c
$directory/wgsl/emit-binding.c
userland/desktop/libglesv2/glsl/module.c
userland/desktop/libglesv2/glsl/arena.c
$directory/base/buffer.c
$directory/base/utf.c
$directory/base/job.c
$directory/vm/number.c
$directory/js/unicode-props-table.c
$directory/webgpu/run-device.c
$directory/webgpu/run-format.c
$directory/webgpu/run-memory.c
$directory/webgpu/run-pipeline.c
$directory/webgpu/run-retire.c
$directory/webgpu/run-sets.c
$directory/webgpu/run-staging.c
$directory/webgpu/run-steps.c
$directory/webgpu/run-submit.c
$directory/webgpu/run-target.c
$directory/webgpu/format.c
$directory/webgpu/limits.c
$directory/gpu/session.c
$directory/gpu/share.c
$directory/gpu/share-fd-posix.c
$directory/base/thread.c
$directory/base/once.c
$directory/base/vector.c
userland/tests/browser-threads/threads-posix.c
"

# The calls the test refuses.
wraps="-Wl,--wrap=vkQueueSubmit -Wl,--wrap=vkAllocateMemory"

# The lists of sources and wraps are split into words on purpose.
# shellcheck disable=SC2086
"$cc" $cflags $includes $sources $wraps -lvulkan -lm -lpthread -o "$work/test" || {
	echo "$name: FAIL (build)"
	exit 1
}

VK_DRIVER_FILES=$icd
VK_ICD_FILENAMES=$icd
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
VK_LAYER_REPORT_FLAGS=error,warn
# The accesses the barriers leave unordered too, which lavapipe would answer right all the same.
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
VK_LAYER_VALIDATE_SYNC=true
# The software GPU works on at most four threads.
LP_NUM_THREADS=4
export VK_DRIVER_FILES VK_ICD_FILENAMES VK_INSTANCE_LAYERS VK_LAYER_REPORT_FLAGS VK_LAYER_ENABLES VK_LAYER_VALIDATE_SYNC LP_NUM_THREADS

# The layer has to be watching: one mistake on purpose must be heard.
ASAN_OPTIONS=detect_leaks=0 timeout 600 "$work/test" --provoke > "$work/provoke.log" 2>&1 || {
	cat "$work/provoke.log"
	echo "$name: FAIL (provoke)"
	exit 1
}
if ! grep -q 'Validation Error' "$work/provoke.log"; then
	cat "$work/provoke.log"
	echo "$name: FAIL (the validation layer is silent)"
	exit 1
fi

if [ -n "$tsan" ]; then
	TSAN_OPTIONS="suppressions=$root/tests/browser-webgpu-run-tsan.supp halt_on_error=0"
	export TSAN_OPTIONS
else
	ASAN_OPTIONS=detect_leaks=1
	UBSAN_OPTIONS=print_stacktrace=1
	export ASAN_OPTIONS UBSAN_OPTIONS
fi
timeout 900 "$work/test" "$@" > "$work/test.log" 2>&1
status=$?
cat "$work/test.log"
messages=$(grep -cE 'Validation (Error|Warning)|UNASSIGNED-' "$work/test.log")
echo "validation messages: $messages"
races=$(grep -c 'WARNING: ThreadSanitizer' "$work/test.log")
if [ -n "$tsan" ]; then
	echo "thread sanitizer reports: $races"
fi
if [ "$status" -ne 0 ] || [ "$messages" -ne 0 ] || [ "$races" -ne 0 ]; then
	echo "$name: FAIL (status $status)"
	exit 1
fi
echo "$name: PASS"
exit 0
