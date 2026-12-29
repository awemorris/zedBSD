#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Generate zedBSD's Vulkan API headers from the Khronos XML registries.

The Khronos registries (vk.xml and video.xml) are distributed under
Apache-2.0 OR MIT.  zedBSD selects MIT and generates its public API headers
solely from the verified XML registry files.

Usage (from the repository root):
    /usr/bin/python3 -I userland/desktop/libvulkan/tools/maintain-registry.py \
        --registry-269 <vk-1.3.269.xml> \
        --registry-309 <vk-1.4.309.xml> \
        --video-309 <video-1.4.309.xml> \
        --output <directory>
"""

import argparse
import hashlib
import os
import re
import sys
import xml.etree.ElementTree as ET


EXPECTED_SHA256 = {
    "registry_269": "a6ddf1e499b7f72b9a5a8fc67cf8bbf20f8fbefe408f2d6942182cb98065a430",
    "registry_309": "1adbeb17c00be04771aac41bbb33850ff83c3503b42dcb2a25a96b4fd79c7e07",
    "video_309": "2b3958236872b5f29e257302653678b2c93d71e855bd89ccbc16b0a86acfc04c",
}

# Selection table for vulkan_core.h (from vk.xml v1.3.269).
CORE_EXTENSIONS = [
    "VK_KHR_surface",
    "VK_KHR_swapchain",
    "VK_KHR_display",
    "VK_KHR_display_swapchain",
    "VK_KHR_incremental_present",
]

# Device-group swapchain declarations excluded from vulkan_core.h.
CORE_EXCLUDED_TYPES = {
    "VkDeviceGroupPresentModeFlagBitsKHR",
    "VkDeviceGroupPresentModeFlagsKHR",
    "VkImageSwapchainCreateInfoKHR",
    "VkBindImageMemorySwapchainInfoKHR",
    "VkAcquireNextImageInfoKHR",
    "VkDeviceGroupPresentCapabilitiesKHR",
    "VkDeviceGroupPresentInfoKHR",
    "VkDeviceGroupSwapchainCreateInfoKHR",
}

CORE_EXCLUDED_COMMANDS = {
    "vkGetDeviceGroupPresentCapabilitiesKHR",
    "vkGetDeviceGroupSurfacePresentModesKHR",
    "vkGetPhysicalDevicePresentRectanglesKHR",
    "vkAcquireNextImage2KHR",
}

# Macros provided by the zedBSD preamble in vulkan_core.h rather than raw XML.
CORE_PREAMBLE_TYPES = {
    "vk_platform",
    "VK_DEFINE_HANDLE",
    "VK_USE_64_BIT_PTR_DEFINES",
    "VK_DEFINE_NON_DISPATCHABLE_HANDLE",
    "VK_NULL_HANDLE",
    "VK_API_VERSION",
    "VK_API_VERSION_1_0",
    "VK_HEADER_VERSION",
    "VK_HEADER_VERSION_COMPLETE",
    "VK_MAKE_VERSION",
    "VK_VERSION_MAJOR",
    "VK_VERSION_MINOR",
    "VK_VERSION_PATCH",
    "VK_MAKE_API_VERSION",
    "VK_API_VERSION_VARIANT",
    "VK_API_VERSION_MAJOR",
    "VK_API_VERSION_MINOR",
    "VK_API_VERSION_PATCH",
}

# Callback function pointer typedefs emitted across multiple lines.
MULTILINE_FUNCPOINTERS = {
    "PFN_vkAllocationFunction",
    "PFN_vkFreeFunction",
    "PFN_vkInternalAllocationNotification",
    "PFN_vkInternalFreeNotification",
    "PFN_vkReallocationFunction",
}

CORE_PREAMBLE = """#define VK_VERSION_1_0 1
#define VK_HEADER_VERSION 269
#define VK_HEADER_VERSION_COMPLETE VK_MAKE_API_VERSION(0, 1, 0, VK_HEADER_VERSION)
#define VK_MAKE_VERSION(major, minor, patch) (((uint32_t)(major) << 22U) | ((uint32_t)(minor) << 12U) | (uint32_t)(patch))
#define VK_MAKE_API_VERSION(variant, major, minor, patch) (((uint32_t)(variant) << 29U) | VK_MAKE_VERSION(major, minor, patch))
#define VK_API_VERSION_1_0 VK_MAKE_VERSION(1, 0, 0)
#define VK_VERSION_MAJOR(version) ((uint32_t)(version) >> 22U)
#define VK_VERSION_MINOR(version) (((uint32_t)(version) >> 12U) & 0x3ffU)
#define VK_VERSION_PATCH(version) ((uint32_t)(version) & 0xfffU)
#define VK_API_VERSION_VARIANT(version) ((uint32_t)(version) >> 29U)
#define VK_API_VERSION_MAJOR(version) (((uint32_t)(version) >> 22U) & 0x7fU)
#define VK_API_VERSION_MINOR(version) VK_VERSION_MINOR(version)
#define VK_API_VERSION_PATCH(version) VK_VERSION_PATCH(version)

#ifndef VK_USE_64_BIT_PTR_DEFINES
#if defined(__LP64__) || defined(_WIN64) || defined(__aarch64__) || defined(__powerpc64__) || (defined(__riscv) && __riscv_xlen == 64)
#define VK_USE_64_BIT_PTR_DEFINES 1
#else
#define VK_USE_64_BIT_PTR_DEFINES 0
#endif
#endif

#define VK_DEFINE_HANDLE(object) typedef struct object##_T *object;
#ifndef VK_DEFINE_NON_DISPATCHABLE_HANDLE
#if VK_USE_64_BIT_PTR_DEFINES
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef struct object##_T *object;
#else
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef uint64_t object;
#endif
#endif

#ifndef VK_NULL_HANDLE
#if !VK_USE_64_BIT_PTR_DEFINES
#define VK_NULL_HANDLE 0ULL
#elif defined(__cplusplus) && __cplusplus >= 201103L
#define VK_NULL_HANDLE nullptr
#elif defined(__cplusplus)
#define VK_NULL_HANDLE 0
#else
#define VK_NULL_HANDLE ((void *)0)
#endif
#endif"""


def file_sha256(path):
    """Return the lowercase hex SHA-256 digest of a file."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def verify_inputs(paths):
    """Verify SHA-256 digests of all required registry inputs before writing."""
    for key, expected in EXPECTED_SHA256.items():
        path = paths[key]
        if not os.path.isfile(path):
            print("maintain-registry: missing input file: %s" % path, file=sys.stderr)
            return False
        actual = file_sha256(path)
        if actual != expected:
            print(
                "maintain-registry: sha256 mismatch for %s: got %s, want %s"
                % (path, actual, expected),
                file=sys.stderr,
            )
            return False
    return True


def make_banner(registry_label, copyright_years):
    """Return the standard zedBSD/MIT file header banner."""
    return (
        "/*\n"
        " * zedBSD\n"
        " * Copyright (C) 2026 Awe Morris\n"
        " *\n"
        " * The zedBSD selection and formatting of this file are Zlib.\n"
        " */\n"
        "\n"
        "/*\n"
        " * Vulkan API declarations made from the Khronos registry (%s) by\n"
        " * userland/desktop/libvulkan/tools/maintain-registry.py.\n"
        " * Copyright %s The Khronos Group Inc.\n"
        " *\n"
        " * The registry is offered under Apache-2.0 or MIT; zedBSD takes it under MIT.\n"
        " *\n"
        " * SPDX-License-Identifier: MIT\n"
        " *\n"
        " * See API-PROVENANCE.md and LICENSE-API.\n"
        " */\n"
    ) % (registry_label, copyright_years)


def api_matches(elem):
    """Return True if the XML element applies to the Vulkan API."""
    api = elem.get("api")
    if not api:
        return True
    return "vulkan" in api.split(",")


def ext_supported(ext):
    """Return True if an XML extension is supported for Vulkan."""
    sup = ext.get("supported")
    if not sup:
        return False
    return "vulkan" in sup.split(",")


def text_without_comments(elem):
    """Collect an element's text and children's text, skipping <comment>."""
    parts = []
    if elem.text:
        parts.append(elem.text)
    for child in elem:
        if child.tag != "comment":
            parts.append(text_without_comments(child))
        if child.tail:
            parts.append(child.tail)
    return "".join(parts)


def compact_ws(text):
    """Collapse whitespace runs into single spaces and strip ends."""
    return re.sub(r"\s+", " ", text).strip()


def format_decl_from_xml(elem, ptr_style="type", pad_col=0):
    """Format a <member> or <param> XML element cleanly.

    ptr_style='type': 'const void* pNext'
    ptr_style='name': 'const void *pNext'
    pad_col>0: pad type portion to pad_col columns (minimum 1 space).
    """
    prefix_parts = []
    if elem.text:
        prefix_parts.append(elem.text)
    name_text = ""
    suffix_parts = []
    seen_name = False
    for child in elem:
        if child.tag == "comment":
            if child.tail:
                (suffix_parts if seen_name else prefix_parts).append(child.tail)
            continue
        if child.tag == "name":
            seen_name = True
            name_text = (child.text or "").strip()
            if child.tail:
                suffix_parts.append(child.tail)
            continue
        txt = text_without_comments(child)
        if not seen_name:
            prefix_parts.append(txt)
            if child.tail:
                prefix_parts.append(child.tail)
        else:
            suffix_parts.append(txt)
            if child.tail:
                suffix_parts.append(child.tail)

    type_str = compact_ws("".join(prefix_parts))
    # Normalize pointer spacing: 'const void *' -> 'const void*', 'const char * const *' -> 'const char* const*'
    type_str = re.sub(r"\s+\*", "*", type_str)
    type_str = re.sub(r"\*\s*const", "* const", type_str)
    type_str = re.sub(r"\*\s+\*", "**", type_str)

    suffix_str = compact_ws("".join(suffix_parts))
    # Normalize bitfield spacing ':24' -> ' : 24', array spacing '[ 4 ]' -> '[4]'
    if suffix_str.startswith(":"):
        suffix_str = " : " + suffix_str[1:].strip()
    elif suffix_str:
        suffix_str = re.sub(r"\s*\[\s*", "[", suffix_str)
        suffix_str = re.sub(r"\s*\]\s*", "]", suffix_str)

    if ptr_style == "name" and type_str.endswith("*") and "*" not in type_str[:-1]:
        base_type = type_str[:-1].rstrip()
        return "%s *%s%s" % (base_type, name_text, suffix_str)

    if pad_col > 0:
        spaces = max(1, pad_col - len(type_str))
        return "%s%s%s%s" % (type_str, " " * spaces, name_text, suffix_str)

    return "%s %s%s" % (type_str, name_text, suffix_str)


def max_enum_name(enum_name, vendor_tags):
    """Compute the synthetic *_MAX_ENUM enumerator name for an enum."""
    suffix = ""
    base = enum_name
    for tag in sorted(vendor_tags, key=len, reverse=True):
        if base.endswith(tag):
            suffix = "_" + tag
            base = base[:-len(tag)]
            break
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", base)
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    return s.upper() + "_MAX_ENUM" + suffix


def format_constant_value(type_str, val_str):
    """Format an API Constant value with appropriate C literal suffix."""
    val = val_str.strip()
    if type_str == "uint32_t" and re.match(r"^[0-9]+$", val):
        return val + "U"
    if type_str == "uint64_t" and re.match(r"^[0-9]+$", val):
        return val + "ULL"
    return val


class VkRegistry:
    """Parsed view of a Khronos vk.xml registry for the Vulkan API."""

    def __init__(self, xml_path):
        self.root = ET.parse(xml_path).getroot()
        self.tags = [t.get("name") for t in self.root.findall("./tags/tag") if t.get("name")]

        self.types = {}
        self.type_order = []
        self.api_constants = {}
        self.enums = {}
        self.enum_meta = {}
        self.commands = {}
        self.command_aliases = {}
        self.features = {}
        self.extensions = {}

        self._parse_types()
        self._parse_enums()
        self._parse_commands()
        self._parse_features_and_extensions()

    def _parse_types(self):
        types_el = self.root.find("types")
        if types_el is None:
            return
        for el in types_el.findall("type"):
            if not api_matches(el):
                continue
            name = el.get("name") or el.findtext("name")
            if not name:
                continue
            if name not in self.types:
                self.type_order.append(name)
            self.types[name] = el

    def _parse_enums(self):
        for el in self.root.findall("enums"):
            ename = el.get("name")
            if ename == "API Constants":
                for c in el.findall("enum"):
                    if not api_matches(c):
                        continue
                    cname = c.get("name")
                    self.api_constants[cname] = {
                        "type": c.get("type"),
                        "value": c.get("value"),
                        "alias": c.get("alias"),
                    }
                continue

            etype = el.get("type")
            bitwidth = int(el.get("bitwidth") or "32")
            self.enum_meta[ename] = {"type": etype, "bitwidth": bitwidth}
            entries = self.enums.setdefault(ename, [])
            seen = {item["name"]: item for item in entries}
            for c in el.findall("enum"):
                if not api_matches(c):
                    continue
                item = self._make_enum_entry(c, bitwidth, ext_number=None)
                if item["name"] not in seen:
                    entries.append(item)
                    seen[item["name"]] = item

    def _make_enum_entry(self, el, bitwidth, ext_number):
        name = el.get("name")
        beta = el.get("protect") == "VK_ENABLE_BETA_EXTENSIONS"
        alias = el.get("alias")
        if alias is not None:
            return {"name": name, "alias": alias, "value": None, "beta": beta}
        bitpos = el.get("bitpos")
        if bitpos is not None:
            val_int = 1 << int(bitpos)
            val_str = "0x%08X" % val_int
            if bitwidth == 64:
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        offset = el.get("offset")
        if offset is not None:
            num = int(el.get("extnumber") or ext_number)
            val_int = 1000000000 + (num - 1) * 1000 + int(offset)
            if el.get("dir") == "-":
                val_int = -val_int
            val_str = str(val_int)
            if bitwidth == 64:
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        val = el.get("value")
        if val is not None:
            val_str = val.strip()
            if bitwidth == 64 and not val_str.endswith("ULL"):
                val_str += "ULL"
            return {"name": name, "alias": None, "value": val_str, "beta": beta}
        raise ValueError("unhandled enum entry: %r" % (el.attrib,))

    def _add_extended_enum(self, el, ext_number):
        target = el.get("extends")
        if not target:
            return
        meta = self.enum_meta.get(target, {"type": "enum", "bitwidth": 32})
        entries = self.enums.setdefault(target, [])
        item = self._make_enum_entry(el, meta["bitwidth"], ext_number=ext_number)
        for existing in entries:
            if existing["name"] == item["name"]:
                # If promoted to non-beta, drop beta guard.
                if not item["beta"]:
                    existing["beta"] = False
                return
        entries.append(item)

    def _parse_commands(self):
        cmds_el = self.root.find("commands")
        if cmds_el is None:
            return
        for el in cmds_el.findall("command"):
            if not api_matches(el):
                continue
            alias = el.get("alias")
            if alias is not None:
                self.command_aliases[el.get("name")] = alias
                continue
            proto = el.find("proto")
            if proto is None:
                continue
            cname = proto.findtext("name")
            self.commands[cname] = el

    def _parse_features_and_extensions(self):
        for feat in self.root.findall("feature"):
            if not api_matches(feat):
                continue
            fname = feat.get("name")
            self.features[fname] = feat
            for req in feat.findall("require"):
                if not api_matches(req):
                    continue
                for e in req.findall("enum"):
                    if not api_matches(e):
                        continue
                    if e.get("extends"):
                        self._add_extended_enum(e, ext_number=None)

        exts_el = self.root.find("extensions")
        if exts_el is None:
            return
        for ext in exts_el.findall("extension"):
            if not ext_supported(ext):
                continue
            ename = ext.get("name")
            enum_num = ext.get("number")
            self.extensions[ename] = ext
            for req in ext.findall("require"):
                if not api_matches(req):
                    continue
                for e in req.findall("enum"):
                    if not api_matches(e):
                        continue
                    if e.get("extends"):
                        self._add_extended_enum(e, ext_number=enum_num)

    def resolve_command(self, name):
        """Return the XML <command> element for name, following aliases."""
        cur = name
        while cur in self.command_aliases:
            cur = self.command_aliases[cur]
        return self.commands[cur]

    def type_deps(self, name):
        """Return direct XML type dependencies required before declaring name."""
        el = self.types.get(name)
        if el is None:
            return []
        deps = []
        alias = el.get("alias")
        if alias:
            deps.append(alias)
            return deps
        cat = el.get("category")
        if cat == "bitmask":
            req = el.get("requires") or el.get("bitvalues")
            if req:
                deps.append(req)
            base_t = el.findtext("type")
            if base_t:
                deps.append(base_t)
        elif cat == "handle":
            parent = el.get("parent")
            if parent:
                for p in parent.split(","):
                    if p != name:
                        deps.append(p)
        elif cat in ("struct", "union"):
            for m in el.findall("member"):
                if not api_matches(m):
                    continue
                for t in m.findall("type"):
                    tname = (t.text or "").strip()
                    if tname and tname != name:
                        deps.append(tname)
        elif cat == "funcpointer":
            for t in el.findall("type"):
                tname = (t.text or "").strip()
                if tname and tname != name:
                    deps.append(tname)
        elif cat == "basetype":
            for t in el.findall("type"):
                tname = (t.text or "").strip()
                if tname and tname != name:
                    deps.append(tname)
        return deps

    def order_types(self, requested, already_emitted, excluded=None):
        """Topologically order requested types (plus transitive deps), deterministically."""
        excluded = excluded or set()
        # Preserve registry document order as the deterministic base ordering.
        doc_rank = {n: i for i, n in enumerate(self.type_order)}
        ordered_req = sorted(set(requested), key=lambda n: doc_rank.get(n, 10**9))

        result = []
        visiting = set()
        emitted = set(already_emitted)

        def visit(tname):
            if tname in emitted or tname in excluded or tname not in self.types:
                return
            if tname in visiting:
                return
            visiting.add(tname)
            for dep in self.type_deps(tname):
                visit(dep)
            visiting.remove(tname)
            emitted.add(tname)
            result.append(tname)

        for tname in ordered_req:
            visit(tname)
        return result

    def emit_api_constant(self, cname):
        """Emit a #define for an API Constant."""
        info = self.api_constants[cname]
        if info["alias"]:
            return "#define %s %s" % (cname, info["alias"])
        return "#define %s %s" % (cname, format_constant_value(info["type"], info["value"]))

    def emit_enum(self, ename):
        """Emit a 32-bit typedef enum or 64-bit static const flag set."""
        meta = self.enum_meta.get(ename, {"type": "enum", "bitwidth": 32})
        entries = self.enums.get(ename, [])

        if meta["bitwidth"] == 64:
            # Resolve alias values to numeric ULL literals (valid in C static const).
            resolved = {}
            for item in entries:
                if item["value"] is not None:
                    resolved[item["name"]] = item["value"]
            changed = True
            while changed:
                changed = False
                for item in entries:
                    if item["name"] not in resolved and item["alias"] in resolved:
                        resolved[item["name"]] = resolved[item["alias"]]
                        changed = True
            lines = []
            for item in entries:
                val = resolved[item["name"]]
                if item["beta"]:
                    lines.append("#ifdef VK_ENABLE_BETA_EXTENSIONS")
                lines.append("static const %s %s = %s;" % (ename, item["name"], val))
                if item["beta"]:
                    lines.append("#endif")
            return "\n".join(lines)

        # Emit non-alias enumerators first, then alias enumerators in dependency
        # order so every alias target is already declared in C.
        base_entries = [item for item in entries if item["alias"] is None]
        alias_entries = [item for item in entries if item["alias"] is not None]
        ordered_entries = list(base_entries)
        declared = {item["name"] for item in base_entries}
        pending = list(alias_entries)
        while pending:
            progressed = []
            still_pending = []
            for item in pending:
                if item["alias"] in declared:
                    ordered_entries.append(item)
                    declared.add(item["name"])
                    progressed.append(item)
                else:
                    still_pending.append(item)
            if not progressed:
                ordered_entries.extend(still_pending)
                break
            pending = still_pending

        lines = ["typedef enum %s {" % ename]
        for item in ordered_entries:
            val = item["alias"] if item["alias"] is not None else item["value"]
            if item["beta"]:
                lines.append("#ifdef VK_ENABLE_BETA_EXTENSIONS")
            lines.append("\t%s = %s," % (item["name"], val))
            if item["beta"]:
                lines.append("#endif")
        lines.append("\t%s = 0x7FFFFFFF" % max_enum_name(ename, self.tags))
        lines.append("} %s;" % ename)
        return "\n".join(lines)

    def emit_type(self, name, ptr_style="type"):
        """Emit the C declaration for a registry <type>."""
        el = self.types[name]
        alias = el.get("alias")
        if alias:
            return "typedef %s %s;" % (alias, name)

        cat = el.get("category")
        if cat == "basetype":
            raw = compact_ws(text_without_comments(el))
            return raw

        if cat == "handle":
            macro = el.findtext("type")
            return "%s(%s)" % (macro, name)

        if cat == "bitmask":
            base_t = el.findtext("type")
            return "typedef %s %s;" % (base_t, name)

        if cat == "enum":
            return self.emit_enum(name)

        if cat in ("struct", "union"):
            lines = ["typedef %s %s {" % (cat, name)]
            for m in el.findall("member"):
                if not api_matches(m):
                    continue
                lines.append("\t%s;" % format_decl_from_xml(m, ptr_style=ptr_style))
            lines.append("} %s;" % name)
            return "\n".join(lines)

        if cat == "funcpointer":
            raw = text_without_comments(el)
            if name in MULTILINE_FUNCPOINTERS:
                # Preserve clean multi-line formatting for allocation callbacks.
                raw_lines = [l.strip() for l in raw.strip().splitlines() if l.strip()]
                out = [compact_ws(raw_lines[0])]
                for pl in raw_lines[1:]:
                    # Normalize pointer spacing and collapse interior alignment spaces.
                    p = compact_ws(pl)
                    p = re.sub(r"\s+\*", "*", p)
                    out.append("\t" + p)
                return "\n".join(out)
            one = compact_ws(raw)
            one = re.sub(r"\s+\*", "*", one)
            return one

        if cat is None or cat == "include":
            return None

        raise ValueError("unsupported type category %r for %s" % (cat, name))

    def emit_command_pfn(self, name, ptr_style="type"):
        """Emit single-line PFN typedef for a Vulkan command."""
        el = self.resolve_command(name)
        proto = el.find("proto")
        ret_parts = []
        if proto.text:
            ret_parts.append(proto.text)
        for ch in proto:
            if ch.tag == "name":
                break
            if ch.tag != "comment":
                ret_parts.append(text_without_comments(ch))
            if ch.tail:
                ret_parts.append(ch.tail)
        ret_type = compact_ws("".join(ret_parts))
        ret_type = re.sub(r"\s+\*", "*", ret_type)

        params = [format_decl_from_xml(p, ptr_style=ptr_style) for p in el.findall("param") if api_matches(p)]
        param_str = ", ".join(params) if params else "void"
        return "typedef %s (VKAPI_PTR *PFN_%s)(%s);" % (ret_type, name, param_str)

    def emit_command_proto(self, name, ptr_style="type", pad_col=0, one_line=False):
        """Emit VKAPI_ATTR ... VKAPI_CALL vkX(...); prototype."""
        el = self.resolve_command(name)
        proto = el.find("proto")
        ret_parts = []
        if proto.text:
            ret_parts.append(proto.text)
        for ch in proto:
            if ch.tag == "name":
                break
            if ch.tag != "comment":
                ret_parts.append(text_without_comments(ch))
            if ch.tail:
                ret_parts.append(ch.tail)
        ret_type = compact_ws("".join(ret_parts))
        ret_type = re.sub(r"\s+\*", "*", ret_type)

        params = [format_decl_from_xml(p, ptr_style=ptr_style, pad_col=pad_col) for p in el.findall("param") if api_matches(p)]
        if one_line:
            param_str = ", ".join(params) if params else "void"
            return "VKAPI_ATTR %s VKAPI_CALL %s(%s);" % (ret_type, name, param_str)
        if not params:
            return "VKAPI_ATTR %s VKAPI_CALL %s(void);" % (ret_type, name)
        lines = ["VKAPI_ATTR %s VKAPI_CALL %s(" % (ret_type, name)]
        for idx, p in enumerate(params):
            term = ");" if idx == len(params) - 1 else ","
            lines.append("\t%s%s" % (p, term))
        return "\n".join(lines)


def collect_extension_items(reg, ext_name, excluded_types=None, excluded_cmds=None):
    """Collect extension macros, types, and commands from an XML extension."""
    excluded_types = excluded_types or set()
    excluded_cmds = excluded_cmds or set()
    ext = reg.extensions[ext_name]
    macros = []
    types = []
    cmds = []
    includes = []
    seen_macros = set()
    seen_types = set()
    seen_cmds = set()

    for req in ext.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "enum":
                if child.get("extends"):
                    continue
                ename = child.get("name")
                if ename in seen_macros:
                    continue
                seen_macros.add(ename)
                if child.get("value") is not None:
                    macros.append("#define %s %s" % (ename, child.get("value")))
                elif child.get("alias") is not None:
                    macros.append("#define %s %s" % (ename, child.get("alias")))
                elif ename in reg.api_constants:
                    macros.append(reg.emit_api_constant(ename))
            elif child.tag == "type":
                tname = child.get("name")
                if tname in excluded_types or tname in seen_types:
                    continue
                tel = reg.types.get(tname)
                if tel is not None and tel.get("category") == "include":
                    inc = text_without_comments(tel).strip()
                    if inc:
                        includes.append(inc)
                    continue
                seen_types.add(tname)
                types.append(tname)
            elif child.tag == "command":
                cname = child.get("name")
                if cname in excluded_cmds or cname in seen_cmds:
                    continue
                seen_cmds.add(cname)
                cmds.append(cname)
    return macros, types, cmds, includes


def generate_vulkan_core(reg269):
    """Generate include/libc/vulkan/vulkan_core.h from vk.xml v1.3.269."""
    out = [make_banner("vk.xml, v1.3.269", "2015-2023")]
    out.append(
        "#ifndef KERN_VULKAN_CORE_H\n"
        "#define KERN_VULKAN_CORE_H\n"
        "\n"
        '#include "vk_platform.h"\n'
        "\n"
        "#ifdef __cplusplus\n"
        'extern "C" {\n'
        "#endif\n"
    )
    out.append(CORE_PREAMBLE + "\n")

    feat10 = reg269.features["VK_VERSION_1_0"]
    core_types = []
    core_consts = []
    core_cmds = []
    seen_consts = set()
    seen_cmds = set()
    for req in feat10.findall("require"):
        if not api_matches(req):
            continue
        for child in req:
            if not api_matches(child):
                continue
            if child.tag == "type":
                tname = child.get("name")
                if tname not in CORE_PREAMBLE_TYPES:
                    core_types.append(tname)
            elif child.tag == "enum":
                if not child.get("extends"):
                    ename = child.get("name")
                    if ename not in seen_consts and ename in reg269.api_constants:
                        seen_consts.add(ename)
                        core_consts.append(ename)
            elif child.tag == "command":
                cname = child.get("name")
                if cname not in seen_cmds:
                    seen_cmds.add(cname)
                    core_cmds.append(cname)

    # Emit basetypes, handles, API constants, then remaining Vulkan 1.0 types in dependency order.
    emitted = set(CORE_PREAMBLE_TYPES)
    all_core_ordered = reg269.order_types(core_types, emitted)

    basetypes = [t for t in all_core_ordered if reg269.types[t].get("category") == "basetype"]
    handles = [t for t in all_core_ordered if reg269.types[t].get("category") == "handle"]
    rest_types = [t for t in all_core_ordered if t not in set(basetypes) and t not in set(handles)]

    for t in basetypes:
        out.append(reg269.emit_type(t))
    for t in handles:
        out.append(reg269.emit_type(t))
    for c in core_consts:
        out.append(reg269.emit_api_constant(c))
    out.append("")

    for t in rest_types:
        code = reg269.emit_type(t)
        if code:
            out.append(code)
            out.append("")

    emitted.update(all_core_ordered)

    # Emit Vulkan 1.0 command PFNs and prototypes.
    for cname in core_cmds:
        out.append(reg269.emit_command_pfn(cname))
    out.append("")
    out.append("#ifndef VK_NO_PROTOTYPES")
    for cname in core_cmds:
        out.append(reg269.emit_command_proto(cname))
        out.append("")
    out.append("#endif")
    out.append("")

    # Emit selected WSI / direct-display extensions.
    for ext_name in CORE_EXTENSIONS:
        macros, etypes, ecmds, _ = collect_extension_items(
            reg269,
            ext_name,
            excluded_types=CORE_EXCLUDED_TYPES,
            excluded_cmds=CORE_EXCLUDED_COMMANDS,
        )
        out.append("#define %s 1" % ext_name)
        for m in macros:
            out.append(m)
        ordered = reg269.order_types(etypes, emitted, excluded=CORE_EXCLUDED_TYPES)
        for t in ordered:
            code = reg269.emit_type(t)
            if code:
                out.append(code)
                out.append("")
        emitted.update(ordered)
        if ecmds:
            for cname in ecmds:
                out.append(reg269.emit_command_pfn(cname))
            out.append("")
            out.append("#ifndef VK_NO_PROTOTYPES")
            for cname in ecmds:
                out.append(reg269.emit_command_proto(cname))
                out.append("")
            out.append("#endif")
        out.append("")

    out.append('#include "vulkan_external.h"\n')
    out.append(
        "#ifdef __cplusplus\n"
        "}\n"
        "#endif\n"
        "\n"
        "#endif\n"
    )
    return "\n".join(out), emitted


def write_text(path, content):
    """Write UTF-8 text creating parent directories as needed."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)


def main():
    parser = argparse.ArgumentParser(description="Generate zedBSD Vulkan headers from Khronos XML registries.")
    parser.add_argument("--registry-269", required=True, help="Path to Vulkan-Headers v1.3.269 vk.xml")
    parser.add_argument("--registry-309", required=True, help="Path to Vulkan-Headers v1.4.309 vk.xml")
    parser.add_argument("--video-309", required=True, help="Path to Vulkan-Headers v1.4.309 video.xml")
    parser.add_argument("--output", required=True, help="Output directory (e.g. include/libc/vulkan)")
    args = parser.parse_args()

    inputs = {
        "registry_269": args.registry_269,
        "registry_309": args.registry_309,
        "video_309": args.video_309,
    }
    if not verify_inputs(inputs):
        return 1

    reg269 = VkRegistry(args.registry_269)
    core_text, _ = generate_vulkan_core(reg269)
    write_text(os.path.join(args.output, "vulkan_core.h"), core_text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
