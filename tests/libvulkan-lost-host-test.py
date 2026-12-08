#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# The host check of libvulkan's results after a lost device
# (userland/desktop/libvulkan/lost.c): every public command the library
# defines whose specification (the Khronos registry, vk.xml) does not list
# VK_ERROR_DEVICE_LOST is wrapped, and each wrapper, when the library's
# command reports a lost device, returns a result the command lists; any
# other result passes through unchanged.
#
# usage: python3 -I tests/libvulkan-lost-host-test.py VK_XML [WORKDIR]
#   run in the repository's top directory; WORKDIR (default build/tmp/lost-test)
#   receives the generated test program.  The last line is
#   "libvulkan-lost-host-test: PASS (N commands)" or a FAIL line.

import glob
import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

LIB = "userland/desktop/libvulkan"


def registry(path):
    root = ET.parse(path).getroot()
    codes = {}
    aliases = {}
    for command in root.find("commands"):
        proto = command.find("proto")
        if proto is None:
            aliases[command.get("name")] = command.get("alias")
            continue
        success = [c for c in (command.get("successcodes") or "").split(",") if c]
        errors = [c for c in (command.get("errorcodes") or "").split(",") if c]
        codes[proto.find("name").text] = (success, errors)
    for name, alias in aliases.items():
        if alias in codes:
            codes[name] = codes[alias]
    return codes


def main():
    codes = registry(sys.argv[1])

    # Only the results the library's headers define (a newer registry lists more).
    known = set(re.findall(r"\b(VK_[A-Z0-9_]+) = -?\d+", open("include/libc/vulkan/vulkan_core.h").read()))
    for name in list(codes):
        success, errors = codes[name]
        codes[name] = ([c for c in success if c in known], [c for c in errors if c in known])
    work = sys.argv[2] if len(sys.argv) > 2 else "build/tmp/lost-test"
    os.makedirs(os.path.join(work, "include"), exist_ok=True)
    link = os.path.join(work, "include", "vulkan")
    if not os.path.exists(link):
        os.symlink(os.path.abspath("include/libc/vulkan"), link)

    # The commands the library defines.
    defined = set()
    for path in glob.glob(os.path.join(LIB, "*.c")) + glob.glob(os.path.join(LIB, "*.inc")):
        if path.endswith("/lost.c"):
            continue
        for match in re.finditer(r"VKAPI_ATTR VkResult VKAPI_CALL\s*\n(vk\w+)\(", open(path).read()):
            defined.add(match.group(1))

    # The wrappers and their parameters.
    text = open(os.path.join(LIB, "lost.c")).read()
    wrapped = {}
    for match in re.finditer(r"^VkResult vulkan_lost_impl_(vk\w+)\((.*?)\);", text, re.M):
        wrapped[match.group(1)] = [p.strip() for p in match.group(2).split(",")]

    failures = []

    # Every command without VK_ERROR_DEVICE_LOST in its list is wrapped, and no other.
    for name in sorted(defined):
        if name not in codes:
            continue
        lists_lost = "VK_ERROR_DEVICE_LOST" in codes[name][1]
        if not lists_lost and name not in wrapped:
            failures.append("%s: not wrapped" % name)
        if lists_lost and name in wrapped:
            failures.append("%s: wrapped though it lists VK_ERROR_DEVICE_LOST" % name)

    # A program that calls each wrapper with the library's command stubbed.
    lines = ["#define VULKAN_LOST_EXPORTS 1", "#include \"internal.h\"", "#include <stdio.h>", "", "static VkResult next_result;", ""]
    for name, params in sorted(wrapped.items()):
        lines.append("VkResult vulkan_lost_impl_%s(%s) { %s return next_result; }" % (
            name, ", ".join(params), " ".join("(void)%s;" % re.findall(r"(\w+)$", p)[0] for p in params)))
    lines.append("")
    lines.append("struct expect { const char *name; VkResult (*call)(void); const VkResult *allowed; unsigned count; VkResult listed_error; };")
    for name, params in sorted(wrapped.items()):
        zero = ", ".join("0" for _ in params)
        allowed = codes[name][0] + codes[name][1]
        lines.append("static VkResult call_%s(void) { return %s(%s); }" % (name, name, zero))
        lines.append("static const VkResult allowed_%s[] = { %s };" % (name, ", ".join(allowed) if allowed else "VK_SUCCESS"))
    lines.append("static const struct expect expects[] = {")
    for name in sorted(wrapped):
        allowed = codes[name][0] + codes[name][1]
        errors = codes[name][1]
        other = errors[0] if errors else "VK_SUCCESS"
        lines.append("\t{\"%s\", call_%s, allowed_%s, %d, %s}," % (name, name, name, max(1, len(allowed)), other))
    lines.append("};")
    lines.append("""
int
main(void)
{
	unsigned index;
	unsigned slot;
	unsigned failures;
	VkResult result;
	int listed;

	failures = 0U;
	for (index = 0U; index < sizeof(expects) / sizeof(expects[0]); index++) {
		/* A lost device: the result is one the command lists. */
		next_result = VK_ERROR_DEVICE_LOST;
		result = expects[index].call();
		listed = 0;
		for (slot = 0U; slot < expects[index].count; slot++) {
			if (expects[index].allowed[slot] == result)
				listed = 1;
		}
		if (!listed || result == VK_ERROR_DEVICE_LOST) {
			printf("FAIL %s: lost device gives %d, not a listed result\\n", expects[index].name, (int)result);
			failures++;
		}

		/* Any other result passes through. */
		next_result = expects[index].listed_error;
		result = expects[index].call();
		if (result != expects[index].listed_error) {
			printf("FAIL %s: %d changed to %d\\n", expects[index].name, (int)expects[index].listed_error, (int)result);
			failures++;
		}
	}
	printf("checked %u\\n", index);
	return failures != 0U;
}
""")
    source = os.path.join(work, "lost-test.c")
    with open(source, "w") as out:
        out.write("\n".join(lines))
    program = os.path.join(work, "lost-test")
    compile_cmd = ["cc", "-std=gnu11", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                   "-I" + os.path.join(work, "include"), "-Iinclude", "-I.", "-I" + LIB,
                   os.path.join(LIB, "lost.c"), source, "-pthread", "-o", program]
    done = subprocess.run(compile_cmd, capture_output=True, text=True)
    if done.returncode != 0:
        print(done.stdout + done.stderr)
        print("libvulkan-lost-host-test: FAIL (compile)")
        return 1
    ran = subprocess.run([program], capture_output=True, text=True, timeout=60)
    print(ran.stdout, end="")
    if ran.returncode != 0:
        failures.append("the program reported failures")
    for failure in failures:
        print("FAIL " + failure)
    if failures:
        print("libvulkan-lost-host-test: FAIL")
        return 1
    print("libvulkan-lost-host-test: PASS (%d commands)" % len(wrapped))
    return 0


if __name__ == "__main__":
    sys.exit(main())
