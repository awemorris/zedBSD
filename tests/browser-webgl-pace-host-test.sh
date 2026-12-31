#!/bin/sh
# Checks on the Linux host, with the software Vulkan of Mesa, that a WebGL page whose pictures take the GPU long leaves
# the page's thread free: tests/browser-webgl/pace.html is rendered with BROWSER_WEBGL=1 while a small library loaded
# before OpenGL ES counts the pictures the layer takes (and may report a device lost).  With one canvas, a timer and a
# CSS animation go on while the animation frame callbacks wait.  With one and with two, the callbacks never run more than
# two ahead of the pictures taken, every drawing becomes a picture and the last picture is shown.  A lost context and a
# lost device let the callbacks go on.  A page that draws once and asks for nothing more is settled with its picture.  The
# Khronos validation layer is turned on when the host has it, and a validation message fails the test.  The files in
# WORK_DIR are written over, and none is removed.
# Last line: browser-webgl-pace-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-webgl-pace-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-webgl-pace}
python=/usr/bin/python3
name=browser-webgl-pace-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd) || exit 1
failures=0

VK_DRIVER_FILES=${VK_DRIVER_FILES:-/usr/share/vulkan/icd.d/lvp_icd.json}
export VK_DRIVER_FILES
LP_NUM_THREADS=${LP_NUM_THREADS:-2}
export LP_NUM_THREADS
VK_INSTANCE_LAYERS=
if [ -f /usr/share/vulkan/explicit_layer.d/VkLayer_khronos_validation.json ]; then
	VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation
else
	echo "note: the host has no Khronos validation layer"
fi
export VK_INSTANCE_LAYERS

# The counter: a picture is taken when the fence after it is found done; PACE_LOSE_AFTER=n reports the device lost
# once n pictures were taken.
cat >"$work/pace.c" <<'C'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define TIMEOUT_EXPIRED		0x911BU
#define UNKNOWN_CONTEXT_RESET	0x8255U

static long taken;
static struct timespec submitted;

static long
since(const struct timespec *from)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - from->tv_sec) * 1000L + (now.tv_nsec - from->tv_nsec) / 1000000L;
}

static void
say(const char *what, long first, long second)
{
	char line[96];
	int length;

	length = snprintf(line, sizeof(line), "PACE %s %ld %ld\n", what, first, second);
	if (write(2, line, (size_t)length) != length)
		abort();
}

unsigned int
eglSwapBuffers(void *display, void *surface)
{
	static unsigned int (*real)(void *, void *);
	struct timespec before;
	unsigned int made;
	long blocked;

	if (real == NULL)
		real = (unsigned int (*)(void *, void *))dlsym(RTLD_NEXT, "eglSwapBuffers");
	clock_gettime(CLOCK_MONOTONIC, &before);
	made = real(display, surface);
	blocked = since(&before);
	clock_gettime(CLOCK_MONOTONIC, &submitted);
	say("swap", blocked, 0L);
	return made;
}

unsigned int
glClientWaitSync(void *sync, unsigned int flags, unsigned long long timeout)
{
	static unsigned int (*real)(void *, unsigned int, unsigned long long);
	unsigned int waited;

	if (real == NULL)
		real = (unsigned int (*)(void *, unsigned int, unsigned long long))dlsym(RTLD_NEXT, "glClientWaitSync");
	waited = real(sync, flags, timeout);
	if (waited != TIMEOUT_EXPIRED) {
		taken++;
		say("picture", taken, since(&submitted));
	}
	return waited;
}

unsigned int
glGetGraphicsResetStatusEXT(void)
{
	static unsigned int (*real)(void);
	const char *after;

	if (real == NULL)
		real = (unsigned int (*)(void))dlsym(RTLD_NEXT, "glGetGraphicsResetStatusEXT");
	after = getenv("PACE_LOSE_AFTER");
	if (after != NULL && taken >= strtol(after, NULL, 10))
		return UNKNOWN_CONTEXT_RESET;
	return real();
}
C
cc -shared -fPIC -O1 -Wall -Wextra -Werror "$work/pace.c" -o "$work/pace.so" -ldl || { echo "$name: FAIL (counter)"; exit 1; }

# Renders one mode of the page, settled for at most the milliseconds given; PACE_LOSE_AFTER from the environment goes
# to the counter.
render() {
	mode=$1
	settle=$2
	sed "s/@MODE@/$mode/" "$root/tests/browser-webgl/pace.html" >"$work/$mode.html" || exit 1
	(
		cd "$work" && BROWSER_WEBGL=1 LD_PRELOAD="$work/pace.so" timeout 600 "$browser" --render-gpu --gpu-first \
			--settle-ms="$settle" --output="$mode.ppm" --width=200 --height=120 "$work/$mode.html" >"$mode.out" 2>"$mode.log"
	)
	status=$?
}

# Reads one run's log in order and checks it; the canvases' colours when the mode shows them.
judge() {
	"$python" -I - "$work/$1.log" "$work/$1.ppm" "$1" "$2" <<'PY'
import re
import sys

log_path, picture_path, mode, status = sys.argv[1:5]
problems = []
taken = 0
frames = 0
lost_at = None
after_lost = 0
done = False
ticks = css = None
times = []
blocked = []
ahead = 0
with open(log_path, errors="replace") as stream:
    for line in stream:
        if re.search(r"VUID-|Validation Error", line):
            problems.append("validation: " + line.strip()[:200])
        match = re.match(r"PACE picture (\d+) (\d+)", line)
        if match:
            taken = int(match.group(1))
            times.append(int(match.group(2)))
            continue
        match = re.match(r"PACE swap (\d+)", line)
        if match:
            blocked.append(int(match.group(1)))
            continue
        match = re.match(r"console: PACE (.*)", line)
        if not match:
            continue
        said = match.group(1)
        if said.startswith("raf "):
            frames = int(said.split()[1])
            if lost_at is None:
                ahead = max(ahead, frames - taken)
            else:
                after_lost += 1
        elif said == "lost":
            lost_at = frames
        elif said.startswith("ticks "):
            ticks, css = int(said.split()[1]), int(said.split()[3])
        elif said == "done":
            done = True

times.sort()
median = times[len(times) // 2] if times else 0
if status != "0":
    problems.append("the browser ended with status " + status)
if not done:
    problems.append("the page did not finish")
if taken == 0:
    problems.append("no picture was taken")
if ahead > 2:
    problems.append("the callbacks ran %d ahead of the pictures taken" % ahead)
if mode in ("one", "two", "settle"):
    wanted = {"one": 8, "two": 16, "settle": 1}[mode]
    if taken != wanted:
        problems.append("%d pictures taken of %d drawings" % (taken, wanted))
    # With two canvases the second submission waits for the first canvas's picture, so only one is timed.
    if mode == "one":
        if ticks is None or ticks <= 3 * frames or css <= 3 * frames:
            problems.append("the timer and the animation did not go on: ticks %s, css %s, frames %d" % (ticks, css, frames))
        if median < 100:
            problems.append("the pictures are not heavy: a median of %d ms" % median)
    with open(picture_path, "rb") as stream:
        data = stream.read()
    magic, width, height, most, body = data.split(None, 4)
    checks = [(32, (0, 255, 0))]
    if mode == "two":
        checks.append((96, (255, 255, 0)))
    for x, colour in checks:
        place = (32 * int(width) + x) * 3
        got = tuple(body[place:place + 3])
        if any(abs(a - b) > 3 for a, b in zip(got, colour)):
            problems.append("the last picture at %d is %r, not %r" % (x, got, colour))
else:
    if lost_at is None:
        problems.append("webglcontextlost did not come")
    elif after_lost < 3:
        problems.append("only %d callbacks after the loss" % after_lost)

print("%s: frames %d, pictures %d, most ahead %d, ticks %s, css %s, median %d ms, longest swap %d ms"
      % (mode, frames, taken, ahead, ticks, css, median, max(blocked) if blocked else 0))
for problem in problems:
    print("FAIL: %s: %s" % (mode, problem))
sys.exit(1 if problems else 0)
PY
}

for mode in one two lose; do
	render "$mode" 60000
	judge "$mode" "$status" || failures=$((failures + 1))
done
render settle 10000
judge settle "$status" || failures=$((failures + 1))
export PACE_LOSE_AFTER=2
render device 60000
unset PACE_LOSE_AFTER
judge device "$status" || failures=$((failures + 1))

if [ $failures -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
