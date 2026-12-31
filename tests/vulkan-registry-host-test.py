#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Host verification of the registry-generated Vulkan API headers.

Checks:
  1. Regeneration byte-for-byte match against committed headers (15 files).
  2. Declaration-by-declaration token match between baseline and target headers
     (enums, structs, unions, typedefs, handles, PFNs, prototypes, static consts,
     forward declarations, preprocessor defines, includes, and beta guards).
  3. C ABI layout and constant value match (sizeof, _Alignof, offsetof, enum
     values, 64-bit flag constants) on LP64 (gcc) and ILP32 (gcc -m32).
  4. C++11 and C17 warning-free syntax checks with and without Wayland support.
  5. Line-format compatibility with the libvulkan maintenance tools.
  6. Negative mutation tests confirming that enum value, member order, and
     parameter type changes are caught.
"""

import argparse
import os
import re
import subprocess
import sys

TOP = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

GENERATED_HEADERS = [
    "vulkan_core.h",
    "vulkan_external.h",
    "vulkan_wayland.h",
    "vulkan_core11.h",
    "vulkan_core12.h",
    "vulkan_video.h",
    "vulkan_display_control.h",
    "vk_video/vulkan_video_codecs_common.h",
    "vk_video/vulkan_video_codec_h264std.h",
    "vk_video/vulkan_video_codec_h264std_decode.h",
    "vk_video/vulkan_video_codec_h264std_encode.h",
    "vk_video/vulkan_video_codec_h265std.h",
    "vk_video/vulkan_video_codec_h265std_decode.h",
    "vk_video/vulkan_video_codec_vp9std.h",
    "vk_video/vulkan_video_codec_vp9std_decode.h",
]

SUPPORT_HEADERS = [
    "vulkan.h",
    "vk_platform.h",
    "vulkan_zedbsd.h",
]

# Allowed differences table: must remain empty.
ALLOWED_DIFFS = {}

TOKEN_RE = re.compile(
    r'"(?:\\.|[^"\\])*"'
    r"|'(?:\\.|[^'\\])*'"
    r"|0[xX][0-9a-fA-F]+[uUlL]*"
    r"|[0-9]+(?:\.[0-9]+)?[fFuUlL]*"
    r"|[A-Za-z_][A-Za-z0-9_]*"
    r"|##|<<|>>|<=|>=|==|!=|&&|\|\||->"
    r"|[^\s]"
)


def strip_comments(text):
    """Strip C and C++ comments while preserving string literals and newlines."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == '"' or ch == "'":
            quote = ch
            out.append(ch)
            i += 1
            while i < n:
                c = text[i]
                out.append(c)
                i += 1
                if c == "\\" and i < n:
                    out.append(text[i])
                    i += 1
                elif c == quote:
                    break
        elif ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif ch == "/" and i + 1 < n and text[i + 1] == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
            out.append(" ")
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def tokenize_str(text):
    """Tokenize a comment-free C fragment into a tuple of tokens."""
    return tuple(TOKEN_RE.findall(text))


def join_continuations(lines):
    """Join backslash-continued lines, tracking starting line numbers."""
    result = []
    i = 0
    n = len(lines)
    while i < n:
        start = i + 1
        line = lines[i]
        while line.endswith("\\") and i + 1 < n:
            line = line[:-1] + " " + lines[i + 1]
            i += 1
        result.append((start, line))
        i += 1
    return result


def parse_define_directive(rest):
    """Parse the remainder of a #define line after '#define'."""
    rest = rest.lstrip(" \t")
    m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)(.*)$", rest)
    if not m:
        raise ValueError("malformed #define: %r" % (rest,))
    name = m.group(1)
    tail = m.group(2)
    if tail.startswith("("):
        # Function-like macro: no whitespace between name and '('.
        close = tail.find(")")
        if close < 0:
            raise ValueError("unclosed parameter list in #define %s" % name)
        params_raw = tail[1:close]
        params = tuple(p.strip() for p in params_raw.split(",") if p.strip())
        body = tokenize_str(tail[close + 1:])
        return name, True, params, body
    return name, False, (), tokenize_str(tail)


def cond_key(cond_stack):
    """Convert internal conditional stack frames into a canonical tuple."""
    return tuple(frame["tag"] for frame in cond_stack if frame["keep"])


def parse_header(path):
    """Parse a Vulkan C header into structured declarations keyed by name."""
    raw = open(path, "r", encoding="utf-8").read()
    stripped = strip_comments(raw)
    logical = join_continuations(stripped.splitlines())

    decls = {
        "guard": None,
        "includes": set(),
        "defines": {},
        "handles": {},
        "fwd": {},
        "enums": {},
        "structs": {},
        "unions": {},
        "typedefs": {},
        "pfns": {},
        "static_consts": {},
        "funcs": {},
    }
    # Member details for ABI checks: {name: [(member_name, is_bitfield), ...]}
    record_fields = {}

    # Stream of items for the C parser: either ("TOK", token, cond_tuple, lineno)
    # or ("DIR", kind, payload, lineno) for directives inside declarations.
    tokens = []
    cond_stack = []
    guard_pending = None
    guard_frame = None
    cplusplus_frames = 0

    for lineno, line in logical:
        s = line.strip()
        if not s:
            continue
        if s.startswith("#"):
            m = re.match(r"^#\s*([A-Za-z_]+)\s*(.*)$", s)
            if not m:
                raise ValueError("%s:%d: malformed directive: %r" % (path, lineno, s))
            directive = m.group(1)
            arg = m.group(2).strip()

            if directive == "ifndef":
                if decls["guard"] is None and not tokens and not cond_stack:
                    guard_pending = arg
                    frame = {"tag": ("ifndef", arg), "keep": False, "is_guard": True, "is_cpp": False, "branches": [("ifndef", arg)]}
                    guard_frame = frame
                    cond_stack.append(frame)
                else:
                    cond_stack.append({"tag": ("ifndef", arg), "keep": True, "is_guard": False, "is_cpp": False, "branches": [("ifndef", arg)]})
                continue

            if directive == "ifdef":
                if arg == "__cplusplus":
                    cplusplus_frames += 1
                    cond_stack.append({"tag": ("ifdef", "__cplusplus"), "keep": False, "is_guard": False, "is_cpp": True, "branches": [("ifdef", "__cplusplus")]})
                else:
                    cond_stack.append({"tag": ("ifdef", arg), "keep": True, "is_guard": False, "is_cpp": False, "branches": [("ifdef", arg)]})
                continue

            if directive == "if":
                expr = tokenize_str(arg)
                cond_stack.append({"tag": ("if", expr), "keep": True, "is_guard": False, "is_cpp": False, "branches": [("if", expr)]})
                continue

            if directive == "elif":
                if not cond_stack:
                    raise ValueError("%s:%d: #elif without #if" % (path, lineno))
                frame = cond_stack[-1]
                expr = tokenize_str(arg)
                prev = tuple(frame["branches"])
                frame["branches"].append(("elif", expr))
                frame["tag"] = ("elif", prev, expr)
                continue

            if directive == "else":
                if not cond_stack:
                    raise ValueError("%s:%d: #else without #if" % (path, lineno))
                frame = cond_stack[-1]
                prev = tuple(frame["branches"])
                frame["branches"].append(("else",))
                frame["tag"] = ("else", prev)
                continue

            if directive == "endif":
                if not cond_stack:
                    raise ValueError("%s:%d: #endif without #if" % (path, lineno))
                frame = cond_stack.pop()
                if frame["is_cpp"]:
                    cplusplus_frames -= 1
                continue

            if directive == "include":
                decls["includes"].add((arg, cond_key(cond_stack)))
                continue

            if directive == "define":
                name, is_func, params, body = parse_define_directive(arg)
                if guard_pending is not None and name == guard_pending and guard_frame in cond_stack:
                    decls["guard"] = (name, is_func, params, body)
                    guard_pending = None
                    continue
                ck = cond_key(cond_stack)
                key = (name, ck)
                if key in decls["defines"]:
                    raise ValueError("%s:%d: duplicate #define %s under %r" % (path, lineno, name, ck))
                decls["defines"][key] = (is_func, params, body)
                continue

            raise ValueError("%s:%d: unsupported directive #%s" % (path, lineno, directive))

        # Ignore extern "C" { and matching } directly inside #ifdef __cplusplus
        if cplusplus_frames > 0:
            tks = tokenize_str(s)
            if tks == ("extern", '"C"', "{") or tks == ("}",):
                continue

        ck = cond_key(cond_stack)
        for tok in tokenize_str(s):
            tokens.append((tok, ck, lineno))

    if cond_stack:
        raise ValueError("%s: unclosed #if/#ifdef stack: %r" % (path, cond_stack))

    # Parse C token stream completely.
    pos = 0
    ntok = len(tokens)

    def peek(offset=0):
        idx = pos + offset
        if idx < ntok:
            return tokens[idx]
        return None

    def expect(val):
        nonlocal pos
        if pos >= ntok or tokens[pos][0] != val:
            got = tokens[pos] if pos < ntok else "EOF"
            raise ValueError("%s: expected %r, got %r" % (path, val, got))
        item = tokens[pos]
        pos += 1
        return item

    def parse_param_list():
        nonlocal pos
        expect("(")
        params = []
        cur = []
        depth = 0
        while pos < ntok:
            tok, _, _ = tokens[pos]
            if tok == "(" :
                depth += 1
                cur.append(tok)
                pos += 1
            elif tok == ")":
                if depth == 0:
                    pos += 1
                    if cur:
                        params.append(tuple(cur))
                    break
                depth -= 1
                cur.append(tok)
                pos += 1
            elif tok == "," and depth == 0:
                params.append(tuple(cur))
                cur = []
                pos += 1
            else:
                cur.append(tok)
                pos += 1
        return tuple(params)

    while pos < ntok:
        tok, ck, lineno = tokens[pos]

        # 1. Handle macro invocation: VK_DEFINE_[NON_DISPATCHABLE_]HANDLE(Name)
        if tok in ("VK_DEFINE_HANDLE", "VK_DEFINE_NON_DISPATCHABLE_HANDLE"):
            macro = tok
            pos += 1
            expect("(")
            hname = tokens[pos][0]
            pos += 1
            expect(")")
            if hname in decls["handles"]:
                raise ValueError("%s:%d: duplicate handle %s" % (path, lineno, hname))
            decls["handles"][hname] = (macro, ck)
            continue

        # 2. Forward struct declaration: struct Name;
        if tok == "struct":
            pos += 1
            sname = tokens[pos][0]
            pos += 1
            expect(";")
            decls["fwd"][sname] = ("struct", ck)
            continue

        # 3. static const Type Name = expr;
        if tok == "static":
            pos += 1
            expect("const")
            type_toks = []
            while pos < ntok and tokens[pos][0] != "=":
                type_toks.append(tokens[pos][0])
                pos += 1
            if len(type_toks) < 2:
                raise ValueError("%s:%d: malformed static const" % (path, lineno))
            cname = type_toks[-1]
            ctype = tuple(type_toks[:-1])
            expect("=")
            expr = []
            while pos < ntok and tokens[pos][0] != ";":
                expr.append(tokens[pos][0])
                pos += 1
            expect(";")
            if cname in decls["static_consts"]:
                raise ValueError("%s:%d: duplicate static const %s" % (path, lineno, cname))
            decls["static_consts"][cname] = (ck, ctype, tuple(expr))
            continue

        # 4. Function prototype: VKAPI_ATTR Ret VKAPI_CALL vkName(params);
        if tok == "VKAPI_ATTR":
            pos += 1
            ret_toks = []
            while pos < ntok and tokens[pos][0] != "VKAPI_CALL":
                ret_toks.append(tokens[pos][0])
                pos += 1
            expect("VKAPI_CALL")
            fname = tokens[pos][0]
            pos += 1
            params = parse_param_list()
            expect(";")
            if fname in decls["funcs"]:
                raise ValueError("%s:%d: duplicate function %s" % (path, lineno, fname))
            decls["funcs"][fname] = (ck, tuple(ret_toks), params)
            continue

        # 5. typedef (enum / struct / union / PFN / simple)
        if tok == "typedef":
            pos += 1
            nxt = peek()
            if nxt is None:
                raise ValueError("%s:%d: EOF after typedef" % (path, lineno))

            if nxt[0] == "enum":
                pos += 1
                ename = tokens[pos][0]
                pos += 1
                expect("{")
                items = {}
                while pos < ntok and tokens[pos][0] != "}":
                    iname, ick, iline = tokens[pos]
                    pos += 1
                    expect("=")
                    val_toks = []
                    while pos < ntok and tokens[pos][0] not in (",", "}"):
                        val_toks.append(tokens[pos][0])
                        pos += 1
                    if not val_toks:
                        raise ValueError("%s:%d: empty enum value for %s" % (path, iline, iname))
                    if iname in items:
                        raise ValueError("%s:%d: duplicate enumerator %s in %s" % (path, iline, iname, ename))
                    items[iname] = (tuple(val_toks), ick)
                    if pos < ntok and tokens[pos][0] == ",":
                        pos += 1
                expect("}")
                ename2 = tokens[pos][0]
                pos += 1
                expect(";")
                if ename != ename2:
                    raise ValueError("%s:%d: enum tag/typedef mismatch %s != %s" % (path, lineno, ename, ename2))
                if ename in decls["enums"]:
                    raise ValueError("%s:%d: duplicate enum %s" % (path, lineno, ename))
                decls["enums"][ename] = (ck, items)
                continue

            if nxt[0] in ("struct", "union"):
                kind = nxt[0]
                pos += 1
                rname = tokens[pos][0]
                pos += 1
                expect("{")
                members = []
                field_meta = []
                while pos < ntok and tokens[pos][0] != "}":
                    m_toks = []
                    m_ck = tokens[pos][1]
                    while pos < ntok and tokens[pos][0] != ";":
                        m_toks.append(tokens[pos][0])
                        pos += 1
                    expect(";")
                    if not m_toks:
                        raise ValueError("%s:%d: empty member in %s" % (path, lineno, rname))
                    members.append((tuple(m_toks), m_ck))
                    # Extract field name and bitfield status for ABI testing.
                    is_bitfield = ":" in m_toks
                    if is_bitfield:
                        colon = m_toks.index(":")
                        mname = m_toks[colon - 1]
                    else:
                        if "[" in m_toks:
                            mname = m_toks[m_toks.index("[") - 1]
                        else:
                            mname = m_toks[-1]
                    field_meta.append((mname, is_bitfield))
                expect("}")
                rname2 = tokens[pos][0]
                pos += 1
                expect(";")
                if rname != rname2:
                    raise ValueError("%s:%d: %s tag/typedef mismatch %s != %s" % (path, lineno, kind, rname, rname2))
                bucket = "structs" if kind == "struct" else "unions"
                if rname in decls[bucket]:
                    raise ValueError("%s:%d: duplicate %s %s" % (path, lineno, kind, rname))
                decls[bucket][rname] = (ck, tuple(members))
                record_fields[rname] = field_meta
                continue

            # Scan to ';' to distinguish PFN typedef from simple typedef.
            start_pos = pos
            scan = pos
            is_pfn = False
            while scan < ntok and tokens[scan][0] != ";":
                if tokens[scan][0] == "VKAPI_PTR":
                    is_pfn = True
                scan += 1
            if is_pfn:
                ret_toks = []
                while pos < ntok and tokens[pos][0] != "(":
                    ret_toks.append(tokens[pos][0])
                    pos += 1
                expect("(")
                expect("VKAPI_PTR")
                expect("*")
                pname = tokens[pos][0]
                pos += 1
                expect(")")
                params = parse_param_list()
                expect(";")
                if pname in decls["pfns"]:
                    raise ValueError("%s:%d: duplicate PFN %s" % (path, lineno, pname))
                decls["pfns"][pname] = (ck, tuple(ret_toks), params)
                continue

            # Simple typedef: typedef <target...> Name;
            td_toks = []
            while pos < ntok and tokens[pos][0] != ";":
                td_toks.append(tokens[pos][0])
                pos += 1
            expect(";")
            if len(td_toks) < 2:
                raise ValueError("%s:%d: malformed typedef at %r" % (path, lineno, td_toks))
            tname = td_toks[-1]
            target = tuple(td_toks[:-1])
            if tname in decls["typedefs"]:
                raise ValueError("%s:%d: duplicate typedef %s" % (path, lineno, tname))
            decls["typedefs"][tname] = (ck, target)
            continue

        raise ValueError("%s:%d: unexpected token %r" % (path, lineno, tok))

    return decls, record_fields


def compare_header_decls(relpath, base_decls, new_decls):
    """Compare all parsed declarations of one header. Returns list of diff strings."""
    diffs = []

    def check_diff(kind, name, msg):
        if (relpath, kind, name) in ALLOWED_DIFFS:
            return
        diffs.append("%s: [%s] %s: %s" % (relpath, kind, name, msg))

    if base_decls["guard"] != new_decls["guard"]:
        check_diff("guard", relpath, "baseline=%r target=%r" % (base_decls["guard"], new_decls["guard"]))

    for inc in sorted(base_decls["includes"] - new_decls["includes"]):
        check_diff("include", str(inc), "missing in target")
    for inc in sorted(new_decls["includes"] - base_decls["includes"]):
        check_diff("include", str(inc), "extra in target")

    for bucket in ("defines", "handles", "fwd", "structs", "unions", "typedefs", "pfns", "static_consts", "funcs"):
        bmap = base_decls[bucket]
        nmap = new_decls[bucket]
        for k in sorted(set(bmap) - set(nmap), key=str):
            check_diff(bucket, str(k), "missing in target")
        for k in sorted(set(nmap) - set(bmap), key=str):
            check_diff(bucket, str(k), "extra in target")
        for k in sorted(set(bmap) & set(nmap), key=str):
            if bmap[k] != nmap[k]:
                check_diff(bucket, str(k), "mismatch:\n  base: %r\n  new:  %r" % (bmap[k], nmap[k]))

    # Detailed per-enumerator comparison for enums.
    benums = base_decls["enums"]
    nenums = new_decls["enums"]
    for ename in sorted(set(benums) - set(nenums)):
        check_diff("enum", ename, "missing in target")
    for ename in sorted(set(nenums) - set(benums)):
        check_diff("enum", ename, "extra in target")
    for ename in sorted(set(benums) & set(nenums)):
        bck, bitems = benums[ename]
        nck, nitems = nenums[ename]
        if bck != nck:
            check_diff("enum", ename, "cond mismatch base=%r new=%r" % (bck, nck))
        for item in sorted(set(bitems) - set(nitems)):
            check_diff("enumerator", "%s.%s" % (ename, item), "missing in target")
        for item in sorted(set(nitems) - set(bitems)):
            check_diff("enumerator", "%s.%s" % (ename, item), "extra in target")
        for item in sorted(set(bitems) & set(nitems)):
            if bitems[item] != nitems[item]:
                check_diff("enumerator", "%s.%s" % (ename, item), "mismatch base=%r new=%r" % (bitems[item], nitems[item]))

    return diffs


def check_declarations(baseline_dir, target_dir):
    """Run Check 2 across all 15 headers. Returns (diffs, parsed_all, fields_all, counts)."""
    all_diffs = []
    parsed_target = {}
    fields_target = {}
    counts = {
        "headers": len(GENERATED_HEADERS),
        "defines": 0,
        "handles": 0,
        "enums": 0,
        "enumerators": 0,
        "structs": 0,
        "unions": 0,
        "members": 0,
        "typedefs": 0,
        "pfns": 0,
        "static_consts": 0,
        "funcs": 0,
    }
    for rel in GENERATED_HEADERS:
        bp = os.path.join(baseline_dir, rel)
        tp = os.path.join(target_dir, rel)
        bdecls, _ = parse_header(bp)
        tdecls, tfields = parse_header(tp)
        parsed_target[rel] = tdecls
        fields_target[rel] = tfields
        all_diffs.extend(compare_header_decls(rel, bdecls, tdecls))
        counts["defines"] += len(tdecls["defines"])
        counts["handles"] += len(tdecls["handles"])
        counts["enums"] += len(tdecls["enums"])
        counts["enumerators"] += sum(len(items) for _, items in tdecls["enums"].values())
        counts["structs"] += len(tdecls["structs"])
        counts["unions"] += len(tdecls["unions"])
        counts["members"] += sum(len(m) for _, m in tdecls["structs"].values())
        counts["members"] += sum(len(m) for _, m in tdecls["unions"].values())
        counts["typedefs"] += len(tdecls["typedefs"])
        counts["pfns"] += len(tdecls["pfns"])
        counts["static_consts"] += len(tdecls["static_consts"])
        counts["funcs"] += len(tdecls["funcs"])
    return all_diffs, parsed_target, fields_target, counts


def generate_abi_source(parsed_all, fields_all):
    """Generate a C11 program printing sizeof, _Alignof, offsetof, and constant values."""
    lines = [
        "#define VK_USE_PLATFORM_WAYLAND_KHR 1",
        "#define VK_ENABLE_BETA_EXTENSIONS 1",
        '#include "vulkan.h"',
        "#include <stddef.h>",
        "#include <stdint.h>",
        "#include <stdio.h>",
        "",
        "int",
        "main(void)",
        "{",
    ]
    seen_handles = set()
    seen_structs = set()
    seen_unions = set()
    seen_enums = set()
    seen_consts = set()

    for rel in GENERATED_HEADERS:
        decls = parsed_all[rel]
        fmeta = fields_all[rel]
        for hname in sorted(decls["handles"]):
            if hname in seen_handles:
                continue
            seen_handles.add(hname)
            lines.append('\tprintf("HANDLE %s %%zu %%zu\\n", sizeof(%s), _Alignof(%s));' % (hname, hname, hname))
        for sname in sorted(decls["structs"]):
            if sname in seen_structs:
                continue
            seen_structs.add(sname)
            lines.append('\tprintf("STRUCT %s %%zu %%zu\\n", sizeof(%s), _Alignof(%s));' % (sname, sname, sname))
            for mname, is_bf in fmeta[sname]:
                if is_bf:
                    continue
                lines.append('\tprintf("FIELD %s.%s %%zu %%zu\\n", offsetof(%s, %s), sizeof(((%s *)0)->%s));' % (
                    sname, mname, sname, mname, sname, mname))
        for uname in sorted(decls["unions"]):
            if uname in seen_unions:
                continue
            seen_unions.add(uname)
            lines.append('\tprintf("UNION %s %%zu %%zu\\n", sizeof(%s), _Alignof(%s));' % (uname, uname, uname))
            for mname, is_bf in fmeta[uname]:
                if is_bf:
                    continue
                lines.append('\tprintf("FIELD %s.%s %%zu %%zu\\n", offsetof(%s, %s), sizeof(((%s *)0)->%s));' % (
                    uname, mname, uname, mname, uname, mname))
        for ename in sorted(decls["enums"]):
            if ename in seen_enums:
                continue
            seen_enums.add(ename)
            _, items = decls["enums"][ename]
            lines.append('\tprintf("ENUMTYPE %s %%zu %%zu\\n", sizeof(%s), _Alignof(%s));' % (ename, ename, ename))
            for iname in sorted(items):
                lines.append('\tprintf("ENUM %s.%s %%lld\\n", (long long)(%s));' % (ename, iname, iname))
        for cname in sorted(decls["static_consts"]):
            if cname in seen_consts:
                continue
            seen_consts.add(cname)
            lines.append('\tprintf("CONST64 %s 0x%%016llx\\n", (unsigned long long)(%s));' % (cname, cname))

    lines.append("\treturn 0;")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def run_abi_dump(src_path, include_dir, bin_path, extra_flags):
    """Compile and execute the ABI dump C program against include_dir."""
    cmd = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-iquote", include_dir, "-I", include_dir] + extra_flags + [src_path, "-o", bin_path]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if res.returncode != 0:
        return None, "compile failed (%s): %s" % (" ".join(cmd), (res.stdout + res.stderr).strip())
    run = subprocess.run([bin_path], capture_output=True, text=True, timeout=60)
    if run.returncode != 0:
        return None, "run failed: rc=%d %s" % (run.returncode, run.stderr.strip())
    return run.stdout, None


def probe_m32(workdir):
    """Check whether gcc -m32 can compile and link on this host."""
    probe_c = os.path.join(workdir, "probe32.c")
    probe_bin = os.path.join(workdir, "probe32")
    with open(probe_c, "w", encoding="utf-8") as f:
        f.write("int main(void) { return 0; }\n")
    res = subprocess.run(["gcc", "-m32", probe_c, "-o", probe_bin], capture_output=True, text=True, timeout=30)
    return res.returncode == 0


def check_abi(baseline_dir, target_dir, parsed_all, fields_all, workdir):
    """Run Check 3 on LP64 and ILP32 (if gcc -m32 is available)."""
    os.makedirs(workdir, exist_ok=True)
    src = os.path.join(workdir, "abi_dump.c")
    with open(src, "w", encoding="utf-8") as f:
        f.write(generate_abi_source(parsed_all, fields_all))

    errors = []
    modes = [("LP64", [])]
    has_m32 = probe_m32(workdir)
    if has_m32:
        modes.append(("ILP32", ["-m32"]))
    else:
        print("NOTE: gcc -m32 unavailable on this host; checking LP64 only")

    summary = {}
    for label, flags in modes:
        base_out, err = run_abi_dump(src, baseline_dir, os.path.join(workdir, "abi_base_" + label), flags)
        if err:
            errors.append("ABI %s baseline: %s" % (label, err))
            continue
        new_out, err = run_abi_dump(src, target_dir, os.path.join(workdir, "abi_new_" + label), flags)
        if err:
            errors.append("ABI %s target: %s" % (label, err))
            continue
        if base_out != new_out:
            blines = base_out.splitlines()
            nlines = new_out.splitlines()
            diff_count = 0
            first_diffs = []
            for idx in range(max(len(blines), len(nlines))):
                bl = blines[idx] if idx < len(blines) else "<EOF>"
                nl = nlines[idx] if idx < len(nlines) else "<EOF>"
                if bl != nl:
                    diff_count += 1
                    if len(first_diffs) < 10:
                        first_diffs.append("  line %d: base=%r vs new=%r" % (idx + 1, bl, nl))
            errors.append("ABI %s mismatch (%d lines):\n%s" % (label, diff_count, "\n".join(first_diffs)))
        else:
            summary[label] = len(base_out.splitlines())
    return errors, summary, has_m32


def check_regeneration(registry_dir, target_dir, workdir):
    """Run Check 1: maintain-registry.py output matches committed 15 files byte-for-byte."""
    out_dir = os.path.join(workdir, "regen")
    os.makedirs(out_dir, exist_ok=True)
    tool = os.path.join(TOP, "userland", "desktop", "libvulkan", "tools", "maintain-registry.py")
    cmd = [
        sys.executable, "-I", tool,
        "--registry-269", os.path.join(registry_dir, "vk-1.3.269.xml"),
        "--registry-309", os.path.join(registry_dir, "vk-1.4.309.xml"),
        "--video-309", os.path.join(registry_dir, "video-1.4.309.xml"),
        "--registry-317", os.path.join(registry_dir, "vk-1.4.317.xml"),
        "--video-317", os.path.join(registry_dir, "video-1.4.317.xml"),
        "--output", out_dir,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
    if res.returncode != 0:
        return ["maintain-registry.py failed (rc=%d): %s" % (res.returncode, (res.stdout + res.stderr).strip())]

    errors = []
    # Check byte-for-byte equality for all 15 files.
    for rel in GENERATED_HEADERS:
        gen_path = os.path.join(out_dir, rel)
        cur_path = os.path.join(target_dir, rel)
        if not os.path.isfile(gen_path):
            errors.append("regen missing output: %s" % rel)
            continue
        if not os.path.isfile(cur_path):
            errors.append("target missing file: %s" % rel)
            continue
        if open(gen_path, "rb").read() != open(cur_path, "rb").read():
            errors.append("regen byte mismatch: %s" % rel)

    # Verify wrong sha256 fails with rc 1 without writing files.
    bad_dir = os.path.join(workdir, "bad-hash-out")
    os.makedirs(bad_dir, exist_ok=True)
    bad_xml = os.path.join(workdir, "bad-vk.xml")
    with open(bad_xml, "w", encoding="utf-8") as f:
        f.write("<registry/>\n")
    bad_cmd = [
        sys.executable, "-I", tool,
        "--registry-269", bad_xml,
        "--registry-309", os.path.join(registry_dir, "vk-1.4.309.xml"),
        "--video-309", os.path.join(registry_dir, "video-1.4.309.xml"),
        "--registry-317", os.path.join(registry_dir, "vk-1.4.317.xml"),
        "--video-317", os.path.join(registry_dir, "video-1.4.317.xml"),
        "--output", bad_dir,
    ]
    bad_res = subprocess.run(bad_cmd, capture_output=True, text=True, timeout=60)
    if bad_res.returncode != 1:
        errors.append("wrong sha256 returned rc=%d, want 1" % bad_res.returncode)
    if os.listdir(bad_dir):
        errors.append("wrong sha256 wrote files: %r" % os.listdir(bad_dir))
    return errors


def check_syntax(target_dir, workdir):
    """Run Check 4: gcc -std=gnu17 and g++ -std=c++11 with -Wall -Wextra -Werror."""
    os.makedirs(workdir, exist_ok=True)
    src_c = os.path.join(workdir, "syntax.c")
    src_cpp = os.path.join(workdir, "syntax.cpp")
    body = '#include "vulkan.h"\n'
    with open(src_c, "w", encoding="utf-8") as f:
        f.write(body)
    with open(src_cpp, "w", encoding="utf-8") as f:
        f.write(body)

    errors = []
    cases = [
        ("gcc-c17", ["gcc", "-std=gnu17", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-iquote", target_dir, "-I", target_dir, src_c]),
        ("gcc-c17-wayland", ["gcc", "-std=gnu17", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-DVK_USE_PLATFORM_WAYLAND_KHR", "-iquote", target_dir, "-I", target_dir, src_c]),
        ("g++-c++11", ["g++", "-std=c++11", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-iquote", target_dir, "-I", target_dir, src_cpp]),
        ("g++-c++11-wayland", ["g++", "-std=c++11", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-DVK_USE_PLATFORM_WAYLAND_KHR", "-iquote", target_dir, "-I", target_dir, src_cpp]),
    ]
    for label, cmd in cases:
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if res.returncode != 0:
            errors.append("syntax %s failed: %s" % (label, (res.stdout + res.stderr).strip()))
    return errors


def check_line_format(target_dir):
    """Run Check 5: verify line shapes required by the libvulkan maintenance tools."""
    errors = []

    # General rules across all 15 generated headers.
    for rel in GENERATED_HEADERS:
        p = os.path.join(target_dir, rel)
        text = open(p, "r", encoding="utf-8").read()
        lines = text.splitlines()
        in_block_comment = False
        in_struct_or_union = False
        for lineno, line in enumerate(lines, 1):
            s = line.strip()
            # No '//' line comments anywhere outside string literals.
            no_str = re.sub(r'"(?:\\.|[^"\\])*"', '""', line)
            if not in_block_comment and "//" in no_str:
                errors.append("%s:%d: C++ line comment forbidden: %r" % (rel, lineno, line))
            if "/*" in no_str and "*/" not in no_str[no_str.find("/*") + 2:]:
                in_block_comment = True
            elif in_block_comment and "*/" in no_str:
                in_block_comment = False

            if in_block_comment:
                continue

            if s.startswith("typedef struct ") or s.startswith("typedef union "):
                if not s.endswith(" {"):
                    errors.append("%s:%d: malformed struct/union start: %r" % (rel, lineno, line))
                in_struct_or_union = True
                continue
            if in_struct_or_union:
                if s.startswith("}"):
                    if not re.match(r"^\}\s+[A-Za-z_][A-Za-z0-9_]*;$", s):
                        errors.append("%s:%d: malformed struct/union end: %r" % (rel, lineno, line))
                    in_struct_or_union = False
                    continue
                if s and not s.startswith("#") and not s.startswith("/*"):
                    if not line.startswith("\t"):
                        errors.append("%s:%d: member not tab-indented: %r" % (rel, lineno, line))
                    if s.count(";") != 1:
                        errors.append("%s:%d: expected one member per line: %r" % (rel, lineno, line))

            if re.match(r"^#define\s+VK_(?:KHR|EXT)_[a-z0-9_]+\s+1\b", s):
                if s != re.sub(r"\s+", " ", s) or "/*" in s or "//" in s:
                    errors.append("%s:%d: extension guard must be clean one-liner: %r" % (rel, lineno, line))

            if s.startswith("VK_DEFINE_HANDLE(") or s.startswith("VK_DEFINE_NON_DISPATCHABLE_HANDLE("):
                if not s.endswith(")"):
                    errors.append("%s:%d: handle macro must be one line: %r" % (rel, lineno, line))

            if "(VKAPI_PTR *PFN_vk" in s:
                callbacks = (
                    "PFN_vkAllocationFunction",
                    "PFN_vkFreeFunction",
                    "PFN_vkInternalAllocationNotification",
                    "PFN_vkInternalFreeNotification",
                    "PFN_vkReallocationFunction",
                )
                is_cb = any(cb in s for cb in callbacks)
                if is_cb:
                    if not s.endswith(")("):
                        errors.append("%s:%d: callback PFN should be multi-line starting with ')(': %r" % (rel, lineno, line))
                else:
                    if not s.endswith(");"):
                        errors.append("%s:%d: command PFN must be one line ending with ');': %r" % (rel, lineno, line))

            if s.startswith("VKAPI_ATTR "):
                if not re.match(r"^VKAPI_ATTR\s+.+\s+VKAPI_CALL\s+vk[A-Za-z0-9_]+\(", s):
                    errors.append("%s:%d: malformed prototype start: %r" % (rel, lineno, line))

    # Emulate maintain-dispatch.noct against target headers + vulkan_zedbsd.h
    # and compare the resulting manifest to userland/desktop/libvulkan/api-commands.tsv.
    dispatch_files = [
        "vulkan_core.h",
        "vulkan_wayland.h",
        "vulkan_external.h",
        "vulkan_video.h",
        "vulkan_display_control.h",
        "vulkan_zedbsd.h",
        "vulkan_core11.h",
        "vulkan_core12.h",
    ]
    ext_map = {
        "#define VK_KHR_wayland_surface 1": "VULKAN_INSTANCE_WAYLAND",
        "#define VK_KHR_surface 1": "VULKAN_INSTANCE_SURFACE",
        "#define VK_KHR_display 1": "VULKAN_INSTANCE_DISPLAY",
        "#define VK_KHR_swapchain 1": "VULKAN_DEVICE_SWAPCHAIN",
        "#define VK_KHR_display_swapchain 1": "VULKAN_DEVICE_DISPLAY_SWAPCHAIN",
        "#define VK_KHR_get_physical_device_properties2 1": "VULKAN_INSTANCE_PROPERTIES2",
        "#define VK_KHR_external_memory_capabilities 1": "VULKAN_INSTANCE_EXTERNAL_MEMORY",
        "#define VK_KHR_external_fence_capabilities 1": "VULKAN_INSTANCE_EXTERNAL_FENCE",
        "#define VK_KHR_external_memory_fd 1": "VULKAN_DEVICE_EXTERNAL_MEMORY_FD",
        "#define VK_KHR_external_fence_fd 1": "VULKAN_DEVICE_EXTERNAL_FENCE_FD",
        "#define VK_KHR_get_memory_requirements2 1": "VULKAN_DEVICE_MEMORY_REQUIREMENTS2",
        "#define VK_KHR_dedicated_allocation 1": "VULKAN_DEVICE_DEDICATED_ALLOCATION",
        "#define VK_KHR_video_queue 1": "VULKAN_DEVICE_VIDEO_QUEUE",
        "#define VK_KHR_video_decode_queue 1": "VULKAN_DEVICE_VIDEO_DECODE_QUEUE",
        "#define VK_KHR_video_encode_queue 1": "VULKAN_DEVICE_VIDEO_ENCODE_QUEUE",
        "#define VK_KHR_synchronization2 1": "VULKAN_DEVICE_SYNCHRONIZATION2",
        "#define VK_KHR_get_surface_capabilities2 1": "VULKAN_INSTANCE_SURFACE_CAPABILITIES2",
        "#define VK_EXT_swapchain_maintenance1 1": "VULKAN_DEVICE_SWAPCHAIN_MAINTENANCE1",
        "#define VK_EXT_display_surface_counter 1": "VULKAN_INSTANCE_SURFACE_COUNTER",
        "#define VK_EXT_display_control 1": "VULKAN_DEVICE_DISPLAY_CONTROL",
        "#define VK_KHR_get_display_properties2 1": "VULKAN_INSTANCE_DISPLAY_PROPERTIES2",
        "#define VK_ZEDBSD_native_compute 1": "VULKAN_DEVICE_NATIVE_COMPUTE",
    }
    skip_pfns = {
        "vkVoidFunction",
        "vkAllocationFunction",
        "vkReallocationFunction",
        "vkFreeFunction",
        "vkInternalAllocationNotification",
        "vkInternalFreeNotification",
    }
    global_cmds = {
        "vkCreateInstance",
        "vkEnumerateInstanceExtensionProperties",
        "vkEnumerateInstanceLayerProperties",
        "vkEnumerateInstanceVersion",
        "vkGetInstanceProcAddr",
    }
    combined = "".join(open(os.path.join(target_dir, fn), "r", encoding="utf-8").read() for fn in dispatch_files)
    extension = "0"
    version = "VULKAN_CORE_1_0"
    manifest_rows = []
    for raw_line in combined.splitlines():
        line = raw_line.strip(" \t")
        if line in ext_map:
            extension = ext_map[line]
        if line == "#define VK_VERSION_1_1 1":
            extension = "0"
            version = "VULKAN_CORE_1_1"
        if line == "#define VK_VERSION_1_2 1":
            extension = "0"
            version = "VULKAN_CORE_1_2"
        at = line.find("(VKAPI_PTR *PFN_vk")
        if at < 0:
            continue
        rest = line[at + 16:]
        end = rest.find(")(")
        if end < 0:
            errors.append("maintain-dispatch: unrecognized PFN line: %r" % line)
            continue
        name = rest[:end]
        arguments = rest[end + 2:]
        if name in skip_pfns:
            continue
        scope = "VULKAN_ENTRY_INSTANCE"
        if arguments.startswith(("VkDevice ", "VkQueue ", "VkCommandBuffer ")):
            scope = "VULKAN_ENTRY_DEVICE"
        if scope == "VULKAN_ENTRY_INSTANCE" and extension.startswith("VULKAN_DEVICE_"):
            scope = "VULKAN_ENTRY_PHYSICAL"
        if name in global_cmds:
            scope = "VULKAN_ENTRY_GLOBAL"
        manifest_rows.append("%s\t%s\t%s\t%s" % (name, scope, extension, version))

    if len(manifest_rows) != 252:
        errors.append("maintain-dispatch simulation: expected 252 records, got %d" % len(manifest_rows))
    tsv_path = os.path.join(TOP, "userland", "desktop", "libvulkan", "api-commands.tsv")
    if os.path.isfile(tsv_path):
        want_rows = [l for l in open(tsv_path, "r", encoding="utf-8").read().splitlines()[1:] if l]
        if set(manifest_rows) != set(want_rows):
            missing = sorted(set(want_rows) - set(manifest_rows))
            extra = sorted(set(manifest_rows) - set(want_rows))
            errors.append("maintain-dispatch manifest diff: missing=%r extra=%r" % (missing[:5], extra[:5]))

    # Emulate maintain-codec.noct struct/member parsing on vulkan_core.h.
    core_lines = open(os.path.join(target_dir, "vulkan_core.h"), "r", encoding="utf-8").read().splitlines()
    codec_handles = []
    codec_records = []
    active = ""
    fields = []
    excluded = {
        "VkBaseInStructure", "VkBaseOutStructure", "VkAllocationCallbacks",
        "VkGraphicsPipelineCreateInfo", "VkWriteDescriptorSet", "VkDescriptorImageInfo",
        "VkClearColorValue", "VkClearValue", "VkClearAttachment", "VkRenderPassBeginInfo",
    }
    for raw_line in core_lines:
        line = raw_line.strip(" \t")
        if line.startswith("#define VK_KHR_surface"):
            break
        if line.startswith("VK_DEFINE_HANDLE(") or line.startswith("VK_DEFINE_NON_DISPATCHABLE_HANDLE("):
            codec_handles.append(line[line.find("(") + 1:line.find(")")])
            continue
        if line.startswith("typedef struct "):
            end = line.find(" {")
            if end < 0:
                errors.append("maintain-codec: malformed struct line: %r" % line)
                continue
            active = line[15:end]
            fields = []
            continue
        if not active:
            continue
        if line.startswith("}"):
            if active not in excluded:
                codec_records.append((active, fields))
            active = ""
            continue
        semi = line.find(";")
        if semi < 0:
            continue
        decl = line[:semi]
        last = decl.rfind(" ")
        if last < 0:
            errors.append("maintain-codec: no space in member %s: %r" % (active, line))
            continue
        mtype = decl[:last]
        mname = decl[last + 1:]
        if mname.startswith("*"):
            errors.append("maintain-codec: pointer '*' attached to member name in %s: %r" % (active, line))
        fields.append((mtype, mname))

    if len(codec_handles) < 25 or len(codec_records) < 90:
        errors.append("maintain-codec simulation: too few handles (%d) or records (%d)" % (len(codec_handles), len(codec_records)))

    # Emulate maintain-commands.noct parsing of *PFN_vkCmd on vulkan_core.h.
    cmd_count = 0
    for raw_line in core_lines:
        line = raw_line.strip(" \t")
        begin = line.find("*PFN_vkCmd")
        if begin < 0:
            continue
        end = line.find(")(")
        if end < 0 or not line.endswith(");"):
            errors.append("maintain-commands: malformed PFN_vkCmd line: %r" % line)
            continue
        params = line[end + 2:len(line) - 2].split(", ")
        for p in params:
            decl = p.strip(" \t")
            last = decl.rfind(" ")
            if last < 0:
                errors.append("maintain-commands: malformed param %r in %r" % (decl, line))
                continue
            pname = decl[last + 1:]
            if pname.startswith("*"):
                errors.append("maintain-commands: pointer '*' attached to param name %r in %r" % (decl, line))
        cmd_count += 1
    if cmd_count != 44:
        errors.append("maintain-commands simulation: expected 44 Vulkan 1.0 vkCmd PFNs, got %d" % cmd_count)

    return errors


def copy_headers_dir(src_dir, dst_dir):
    """Copy the 15 generated headers and 3 support headers into dst_dir."""
    os.makedirs(os.path.join(dst_dir, "vk_video"), exist_ok=True)
    for rel in GENERATED_HEADERS + SUPPORT_HEADERS:
        sp = os.path.join(src_dir, rel)
        dp = os.path.join(dst_dir, rel)
        if os.path.isfile(sp):
            with open(sp, "rb") as fin, open(dp, "wb") as fout:
                fout.write(fin.read())


def check_mutations(baseline_dir, target_dir, workdir):
    """Run Check 6: mutate enum value, struct member order, and param type; verify failure."""
    errors = []

    # 1. Change one enum value: VK_IMAGE_LAYOUT_GENERAL = 1 -> 999
    mut1 = os.path.join(workdir, "mut_enum")
    copy_headers_dir(target_dir, mut1)
    core1 = os.path.join(mut1, "vulkan_core.h")
    txt = open(core1, "r", encoding="utf-8").read()
    new_txt, n = re.subn(r"\bVK_IMAGE_LAYOUT_GENERAL\s*=\s*1\b", "VK_IMAGE_LAYOUT_GENERAL = 999", txt, count=1)
    if n != 1:
        errors.append("mutation(enum): pattern not found")
    else:
        open(core1, "w", encoding="utf-8").write(new_txt)
        diffs, parsed, fields, _ = check_declarations(baseline_dir, mut1)
        abi_errs, _, _ = check_abi(baseline_dir, mut1, parsed, fields, os.path.join(workdir, "mut_enum_abi"))
        if not diffs:
            errors.append("mutation(enum): declaration comparison failed to catch enum value change")
        if not abi_errs:
            errors.append("mutation(enum): ABI check failed to catch enum value change")

    # 2. Swap one pair of struct members in VkSubresourceLayout (offset and size)
    mut2 = os.path.join(workdir, "mut_member")
    copy_headers_dir(target_dir, mut2)
    core2 = os.path.join(mut2, "vulkan_core.h")
    txt = open(core2, "r", encoding="utf-8").read()
    pat = r"(typedef\s+struct\s+VkExtent2D\s*\{\s*\n)([^\n]+\n)([^\n]+\n)"
    new_txt, n = re.subn(pat, r"\1\3\2", txt, count=1)
    if n != 1:
        errors.append("mutation(member): pattern not found")
    else:
        open(core2, "w", encoding="utf-8").write(new_txt)
        diffs, parsed, fields, _ = check_declarations(baseline_dir, mut2)
        abi_errs, _, _ = check_abi(baseline_dir, mut2, parsed, fields, os.path.join(workdir, "mut_member_abi"))
        if not diffs:
            errors.append("mutation(member): declaration comparison failed to catch swapped members")
        if not abi_errs:
            errors.append("mutation(member): ABI check failed to catch swapped members")

    # 3. Change one function parameter type: uint32_t firstBinding -> int32_t firstBinding in vkCmdBindVertexBuffers
    mut3 = os.path.join(workdir, "mut_param")
    copy_headers_dir(target_dir, mut3)
    core3 = os.path.join(mut3, "vulkan_core.h")
    txt = open(core3, "r", encoding="utf-8").read()
    new_txt, n = re.subn(r"\buint32_t\s+firstBinding\b", "int32_t firstBinding", txt, count=1)
    if n != 1:
        errors.append("mutation(param): pattern not found")
    else:
        open(core3, "w", encoding="utf-8").write(new_txt)
        diffs, _, _, _ = check_declarations(baseline_dir, mut3)
        if not diffs:
            errors.append("mutation(param): declaration comparison failed to catch parameter type change")

    return errors


def main():
    parser = argparse.ArgumentParser(description="Verify registry-generated Vulkan headers.")
    parser.add_argument("--registry-dir", default=os.environ.get("VULKAN_REGISTRY_DIR", ""))
    parser.add_argument("--baseline", default=os.environ.get("VULKAN_BASELINE", ""))
    parser.add_argument("--target", default=os.path.join(TOP, "include", "libc", "vulkan"))
    parser.add_argument("--workdir", default=os.path.join(TOP, "build", "tmp", "vulkan-registry-host-test"))
    parser.add_argument("--compare-only", action="store_true", help="Run only checks 2, 3, and 6 (baseline comparison and mutation checks)")
    args = parser.parse_args()

    if not args.baseline or not os.path.isdir(args.baseline):
        print("vulkan-registry-host-test: 未実施 (VULKAN_BASELINE missing)", file=sys.stderr)
        return 2
    if not args.compare_only:
        if not args.registry_dir or not os.path.isdir(args.registry_dir):
            print("vulkan-registry-host-test: 未実施 (VULKAN_REGISTRY_DIR missing)", file=sys.stderr)
            return 2

    os.makedirs(args.workdir, exist_ok=True)
    failures = []

    if not args.compare_only:
        regen_errs = check_regeneration(args.registry_dir, args.target, args.workdir)
        if regen_errs:
            for e in regen_errs:
                print("FAIL [1:regen] " + e)
            failures.extend(regen_errs)
        else:
            print("PASS [1:regen] 15 headers byte-identical to maintain-registry.py output")

    decl_diffs, parsed_target, fields_target, counts = check_declarations(args.baseline, args.target)
    if decl_diffs:
        for d in decl_diffs[:50]:
            print("FAIL [2:decls] " + d)
        if len(decl_diffs) > 50:
            print("FAIL [2:decls] ... and %d more differences" % (len(decl_diffs) - 50))
        failures.extend(decl_diffs)
    else:
        print(
            "PASS [2:decls] 0 diffs across %d headers "
            "(enums=%d enumerators=%d structs=%d unions=%d members=%d "
            "handles=%d typedefs=%d pfns=%d funcs=%d static_consts=%d defines=%d)"
            % (
                counts["headers"], counts["enums"], counts["enumerators"],
                counts["structs"], counts["unions"], counts["members"],
                counts["handles"], counts["typedefs"], counts["pfns"],
                counts["funcs"], counts["static_consts"], counts["defines"],
            )
        )

    abi_errs, abi_summary, has_m32 = check_abi(args.baseline, args.target, parsed_target, fields_target, os.path.join(args.workdir, "abi"))
    if abi_errs:
        for e in abi_errs:
            print("FAIL [3:abi] " + e)
        failures.extend(abi_errs)
    else:
        summary_txt = ", ".join("%s=%d checks" % (k, v) for k, v in sorted(abi_summary.items()))
        print("PASS [3:abi] 0 diffs (%s)" % summary_txt)

    if not args.compare_only:
        syntax_errs = check_syntax(args.target, os.path.join(args.workdir, "syntax"))
        if syntax_errs:
            for e in syntax_errs:
                print("FAIL [4:syntax] " + e)
            failures.extend(syntax_errs)
        else:
            print("PASS [4:syntax] gcc -std=gnu17 and g++ -std=c++11 clean (with and without Wayland)")

        fmt_errs = check_line_format(args.target)
        if fmt_errs:
            for e in fmt_errs[:30]:
                print("FAIL [5:format] " + e)
            if len(fmt_errs) > 30:
                print("FAIL [5:format] ... and %d more format errors" % (len(fmt_errs) - 30))
            failures.extend(fmt_errs)
        else:
            print("PASS [5:format] line format and libvulkan tool compatibility verified (252 dispatch, 44 vkCmd)")

    mut_errs = check_mutations(args.baseline, args.target, os.path.join(args.workdir, "mutate"))
    if mut_errs:
        for e in mut_errs:
            print("FAIL [6:mutate] " + e)
        failures.extend(mut_errs)
    else:
        print("PASS [6:mutate] enum value, struct member order, and parameter type mutations caught")

    if failures:
        print("vulkan-registry-host-test: FAIL (%d errors)" % len(failures))
        return 1
    print("vulkan-registry-host-test: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
