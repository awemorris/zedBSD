#!/usr/bin/env python3
"""Writes the expected values of the pages of tests/browser-surface/ as a script.

 python3 -I tests/browser-surface-tables.py OUTPUT.js

The values come from the observed surface (bind/surface-chrome.tsv: the names of the global object in the
order Chromium 156 reports them, and the members of each interface) and from the interfaces this browser
decided to make when a page first uses their names (bind/surface-expose.tsv), never from what the browser
makes.  The output defines these globals:

  SURFACE_ORDER   the names of the global object in the observed order
  SURFACE_LAZY    one entry per interface made when first used: its name, the observed parent, the length of
                  its interface object, the members of its prototype (without the constructor property) and
                  of its interface object, each as [name, kind, number] (the members the browser leaves out
                  not among them), and whether new is refused
  SURFACE_HIDDEN  the names shown by an environment variable that does not show them now; SURFACE_LAZY leaves
                  them out, and the pages check that the global object does not have them
  SURFACE_SVG_TAGS the SVG elements' local names with the name of the interface whose prototype their objects have

zedBSD
Copyright (C) 2026 Awe Morris
SPDX-License-Identifier: Zlib
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIND = os.path.join(ROOT, "userland", "desktop", "libbrowser", "bind")

# The names shown by an environment variable.
SHOWN_BY_ENVIRONMENT = {"BROWSER_WEBAUDIO": ["BaseAudioContext", "OfflineAudioContext", "AudioNode", "AudioDestinationNode",
                                             "AudioParam", "AudioScheduledSourceNode", "GainNode", "ConstantSourceNode",
                                             "AudioBuffer", "AudioBufferSourceNode", "OscillatorNode", "PeriodicWave",
                                             "OfflineAudioCompletionEvent"],
                        "BROWSER_WEBGL": ["WebGLRenderingContext", "WebGLObject", "WebGLBuffer", "WebGLShader", "WebGLProgram",
                                          "WebGLUniformLocation", "WebGLActiveInfo", "WebGLShaderPrecisionFormat",
                                          "WebGLTexture", "WebGLFramebuffer", "WebGLRenderbuffer"]}


def rows(path):
	"""Returns the rows of a tab separated file whose lines do not start with '#'."""
	result = []
	with open(path, "r", encoding="utf-8") as stream:
		for line in stream:
			line = line.rstrip("\n")
			if line == "" or line.startswith("#"):
				continue
			result.append(line.split("\t"))
	return result


def number(text):
	"""Returns a member's length or constant as a number (0 when the file has '-')."""
	if text == "-":
		return 0
	return float(text) if "." in text else int(text)


def main():
	if len(sys.argv) != 2:
		sys.stderr.write("usage: browser-surface-tables.py OUTPUT.js\n")
		return 2

	# The observed rows.
	order = []
	parents = {}
	lengths = {}
	proto = {}
	statics = {}
	for row in rows(os.path.join(BIND, "surface-chrome.tsv")):
		if row[0] == "G":
			order.append(row[1])
		elif row[0] == "I":
			parents[row[1]] = row[2]
			lengths[row[1]] = number(row[3])
		elif row[0] == "P" and row[2] != "constructor":
			proto.setdefault(row[1], []).append([row[2], row[3], number(row[4])])
		elif row[0] == "S":
			statics.setdefault(row[1], []).append([row[2], row[3], number(row[4])])

	# The members this browser leaves out (M rows that say absent), and the SVG elements' local names (T rows).
	absent = set()
	svg_tags = []
	expose = rows(os.path.join(BIND, "surface-expose.tsv"))
	for row in expose:
		if row[0] == "M" and row[3] == "absent":
			absent.add((row[1], row[2]))
		elif row[0] == "T":
			svg_tags.append([row[1], row[2]])

	# The names that no environment variable shows now: one is shown when its variable is 1.
	hidden = []
	for variable, names in SHOWN_BY_ENVIRONMENT.items():
		if os.environ.get(variable) != "1":
			hidden.extend(names)

	# The interfaces made when first used.
	lazy = []
	for row in expose:
		if row[0] == "X" and row[2] == "lazy" and row[1] not in hidden:
			name = row[1]
			lazy.append({"name": name, "parent": parents[name], "length": lengths[name], "illegal": row[3] == "illegal",
			             "proto": [m for m in proto.get(name, []) if (name, m[0]) not in absent],
			             "statics": [m for m in statics.get(name, []) if (name, m[0]) not in absent]})

	# The script.
	with open(sys.argv[1], "w", encoding="utf-8") as stream:
		stream.write("var SURFACE_ORDER = " + json.dumps(order) + ";\n")
		stream.write("var SURFACE_LAZY = " + json.dumps(lazy) + ";\n")
		stream.write("var SURFACE_SVG_TAGS = " + json.dumps(svg_tags) + ";\n")
		stream.write("var SURFACE_HIDDEN = " + json.dumps(hidden) + ";\n")
	return 0


sys.exit(main())
