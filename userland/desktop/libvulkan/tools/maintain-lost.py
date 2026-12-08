#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
#
# Writes lost-names.h and lost.c: the library's public commands whose
# specification does not list VK_ERROR_DEVICE_LOST among their results get a
# wrapper that reports, after the device is lost, a result the command does
# list (the registry's errorcodes), while the library keeps
# VK_ERROR_DEVICE_LOST internally.
#
# usage: python3 -I tools/maintain-lost.py VK_XML
#   run in userland/desktop/libvulkan; VK_XML is the Khronos registry
#   (Vulkan-Headers registry/vk.xml).  Reads the commands the library
#   defines from its sources and their parameters from the headers of
#   include/libc/vulkan (HEADERS).

import glob
import os
import re
import sys
import xml.etree.ElementTree as ET

HEADERS = ["../../../include/libc/vulkan/" + name for name in ("vulkan_core.h", "vulkan_core11.h", "vulkan_core12.h", "vulkan_external.h", "vulkan_display_control.h", "vulkan_video.h", "vulkan_wayland.h")]

# A mapping chosen for a command whatever its first listed error: a lost
# device cannot map memory (vkMapMemory lists VK_ERROR_MEMORY_MAP_FAILED).
OVERRIDES = {
    "vkMapMemory": "VK_ERROR_MEMORY_MAP_FAILED",
    "vkMapMemory2": "VK_ERROR_MEMORY_MAP_FAILED",
    "vkMapMemory2KHR": "VK_ERROR_MEMORY_MAP_FAILED",
}

# The order in which a listed error is preferred as the lost device's result.
PREFERENCE = ["VK_ERROR_OUT_OF_DEVICE_MEMORY", "VK_ERROR_OUT_OF_HOST_MEMORY", "VK_ERROR_SURFACE_LOST_KHR"]


def registry_codes(path):
    root = ET.parse(path).getroot()
    codes = {}
    aliases = {}
    for command in root.find("commands"):
        proto = command.find("proto")
        if proto is None:
            aliases[command.get("name")] = command.get("alias")
            continue
        codes[proto.find("name").text] = (command.get("successcodes") or "", command.get("errorcodes") or "")
    for name, alias in aliases.items():
        if alias in codes:
            codes[name] = codes[alias]
    return codes


def defined_commands():
    found = set()
    for path in sorted(glob.glob("*.c") + glob.glob("*.inc")):
        if path == "lost.c":
            continue
        text = open(path).read()
        for match in re.finditer(r"VKAPI_ATTR VkResult VKAPI_CALL\s*\n(vk\w+)\(", text):
            found.add(match.group(1))
    return found


def prototypes():
    result = {}
    for path in HEADERS:
        text = open(path).read()
        for match in re.finditer(r"VKAPI_ATTR VkResult VKAPI_CALL (vk\w+)\(\s*(.*?)\);", text, re.S):
            params = [p.strip() for p in match.group(2).split(",")]
            result.setdefault(match.group(1), params)
    return result


def param_name(param):
    return re.findall(r"(\w+)(?:\[\w*\])?$", param)[0]


def main():
    codes = registry_codes(sys.argv[1])
    protos = prototypes()
    chosen = []
    for name in sorted(defined_commands()):
        if name not in codes or name not in protos:
            continue
        errors = [c for c in codes[name][1].split(",") if c]
        if "VK_ERROR_DEVICE_LOST" in errors:
            continue
        result = OVERRIDES.get(name)
        if result is None:
            for candidate in PREFERENCE:
                if candidate in errors:
                    result = candidate
                    break
        if result is None:
            result = "VK_SUCCESS"
        chosen.append((name, result, errors, codes[name][0]))

    with open("lost-names.h", "w") as out:
        out.write("/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n")
        out.write("/*\n * The internal names of the public commands lost.c wraps (written by\n")
        out.write(" * tools/maintain-lost.py from the Khronos registry): the library's own\n")
        out.write(" * definitions and calls use them, so internal callers still see\n")
        out.write(" * VK_ERROR_DEVICE_LOST, and only lost.c and the dispatch table, which\n")
        out.write(" * define VULKAN_LOST_EXPORTS, see the public names.\n */\n\n")
        out.write("#ifndef VULKAN_LOST_NAMES_H\n#define VULKAN_LOST_NAMES_H\n\n#ifndef VULKAN_LOST_EXPORTS\n")
        for name, _, _, _ in chosen:
            out.write("#define %s vulkan_lost_impl_%s\n" % (name, name))
        out.write("#endif\n\n#endif\n")

    with open("lost.c", "w") as out:
        out.write("/*\n * zedBSD\n * Copyright (C) 2026 Awe Morris\n *\n * SPDX-License-Identifier: Zlib\n */\n\n")
        out.write("/*\n * The public commands whose specification does not list\n")
        out.write(" * VK_ERROR_DEVICE_LOST (written by tools/maintain-lost.py from the Khronos\n")
        out.write(" * registry, vk.xml's errorcodes): each calls the library's definition and,\n")
        out.write(" * when that reports a lost device, returns a result the command lists\n")
        out.write(" * instead (Vulkan specification, \"Lost Device\": a command that does not\n")
        out.write(" * list VK_ERROR_DEVICE_LOST keeps to the results it lists).  The library\n")
        out.write(" * keeps the loss itself, which the commands that list it report.\n */\n\n")
        out.write("#define VULKAN_LOST_EXPORTS 1\n\n#include \"internal.h\"\n\n")
        for name, result, errors, success in chosen:
            params = protos[name]
            out.write("VkResult vulkan_lost_impl_%s(%s);\n" % (name, ", ".join(params)))
        out.write("\n")
        for name, result, errors, success in chosen:
            params = protos[name]
            args = ", ".join(param_name(p) for p in params)
            listed = ", ".join(errors) if errors else "no error"
            out.write("/*\n * %s, which lists %s: a lost device reports %s.\n */\n" % (name, listed, result))
            out.write("VKAPI_ATTR VkResult VKAPI_CALL\n%s(\n" % name)
            out.write(",\n".join("\t" + p for p in params))
            out.write(")\n{\n\tVkResult status;\n\n")
            out.write("\t/* The library's command. */\n")
            out.write("\tstatus = vulkan_lost_impl_%s(%s);\n\n" % (name, args))
            out.write("\t/* A lost device reports a result the command lists. */\n")
            out.write("\tif (status == VK_ERROR_DEVICE_LOST)\n\t\treturn %s;\n\n" % result)
            out.write("\t/* Any other result, as the library reported it. */\n")
            out.write("\treturn status;\n}\n\n")


if __name__ == "__main__":
    main()
