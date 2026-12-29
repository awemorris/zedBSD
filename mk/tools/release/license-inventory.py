#!/usr/bin/env python3
# zedBSD; Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""The license inventory of a zedBSD image.

For one or more image configurations (their union is the release), it asks make what the image holds -- the
userland packages selected after dependencies, the kernel options, the license files and +LICENSE indexes each
package and the root's own lists (mk/rootfs.mk) put under /usr/share/licenses/, the package version variables
and the sources the kernel, the C library and the selected programs are built from -- and checks them using
mk/tools/rootfs-licenses.py and mk/tools/release/license-components.json:

  * every built source with a non-Zlib SPDX line or a third-party copyright line is covered by a prefix in
    "paths", and any license directory it names is in the image;
  * every required directory in "directories" is in the image;
  * every item in "versions" appears once in the indexes and its version matches the make variable;
  * every +LICENSE index in the image (from --rootfs or from the source paths dumped by make) is valid;
  * with --build, the packages that come into the root because a selected package needs them are part of the
    image too, found from the build's records as mk/tools/rootfs-packages.py finds them;
  * no directory is GPL-family unless "decisions" marks it as "decided" with its decision source (or "decision",
    which fails until decided);
  * with --distfiles, the external packages' archives are searched for GPL text.

It writes the inventory as Markdown (--markdown or stdout).  The exit status is 0 when no problem is found,
1 when any check fails, and 2 for a usage or make error.

  mk/tools/release/license-inventory.py --config config.mk \
      [--config OTHER-config.mk] [--build BUILD] [--rootfs BUILD/rootfs] [--distfiles build/distfiles] \
      [--markdown OUT.md]

--build names the build directory of one configuration after its packages were made (one --config only).
"""

import argparse
import importlib.util
import json
import os
import re
import shlex
import subprocess
import sys
import tarfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
COMPONENTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "license-components.json")
ROOTFS_PACKAGES = os.path.join(ROOT, "mk", "tools", "rootfs-packages.py")
ROOTFS_LICENSES = os.path.join(ROOT, "mk", "tools", "rootfs-licenses.py")
SPDX = re.compile(r"SPDX-License-Identifier:\s*([^*\n]+?)\s*(?:\*/)?\s*$", re.M)
GPL_TEXT = re.compile(rb"GNU General Public License|GNU Lesser General Public|SPDX-License-Identifier: *L?GPL")
GPL_LICENSE = re.compile(r"\bL?GPL\b|GNU General|GNU Lesser")
SOURCE_SUFFIXES = (".c", ".S", ".h", ".inc", ".cc", ".cpp")
LICENSE_PREFIX = "/usr/share/licenses/"

# The make fragments that print what an image holds, one record a line, fields split by "|". The top Makefile gives the
# platform and the variables its platform make needs, the platform make gives the packages, the kernel options and
# sources and the variables a package make needs, and each package's own make gives its programs, sources, installed
# license files with their sources, and version/archive variables.
TOP_DUMP = r"""
zedbsd-license-top:
	@printf 'platform|%s\n' '$(PLATFORM)'
	@printf 'export|%s\n' '$(EXPORT_LIST)'
"""

PLATFORM_DUMP = r"""
# The dynamic loader's sources are named in the platforms' rules, not in a variable; the folder holds every
# architecture's, and all of them are looked at.
zedbsd-license-platform:
	@$(foreach d,$(PROGRAM_DIRS),printf 'package|%s\n' '$(d)';)
	@printf 'directory|%s\n' $(ALL_PROGRAM_DIRS)
	@$(foreach v,$(filter CONFIG_DRIVER_%,$(.VARIABLES)),$(if $(filter y,$($(v))),printf 'driver|%s\n' '$(v)';))
	@printf 'root|%s\n' $(ROOTFS_FILES)
	@printf 'kernel|%s\n' $(sort $(filter src/%,$(KERN_SOURCES)))
	@printf 'libc|%s\n' $(sort $(filter src/libc/%,$(LIBC_SOURCES) $(LIBM_SOURCES) $(COMPILER_RT_SOURCES) $(RT_INT_SOURCES) $(RT_FP_SOURCES) $(CRT0_SRC) $(CRT1_SRC) $(CRT0_ASM) $(CRT1_ASM)))
	@printf 'libc|%s\n' $(wildcard src/rtld/*.c src/rtld/*.S)
	@printf 'submake|%s\n' '$(SUBMAKE_CONFIG)'
"""

PACKAGE_DUMP = r"""
zedbsd-license-package:
	@printf 'target|%s\n' '$(STANDALONE_TARGET_TRIPLE)'
	@$(foreach v,$(filter STANDALONE_SOURCES_%,$(.VARIABLES)),printf 'program|%s\n' '$(patsubst STANDALONE_SOURCES_%,%,$(v))';)
	@$(foreach v,$(filter STANDALONE_SOURCES_%,$(.VARIABLES)),$(foreach s,$($(v)),printf 'source|%s|%s\n' '$(patsubst STANDALONE_SOURCES_%,%,$(v))' '$(s)';))
	@$(foreach r,$(filter /usr/share/licenses/%,$(STANDALONE_ROOT_FILES)),printf 'license|%s\n' '$(r)';)
	@$(foreach v,$(filter %_VERSION %_ARCHIVE,$(.VARIABLES)),$(if $(filter file override,$(origin $(v))),printf 'var|%s|%s\n' '$(v)' '$($(v))';))
"""


def load_module(name, path):
	"""Loads a Python module by file path without writing bytecode."""
	sys.dont_write_bytecode = True
	specification = importlib.util.spec_from_file_location(name, path)
	module = importlib.util.module_from_spec(specification)
	specification.loader.exec_module(module)
	return module


def run_make(arguments, fragment, scratch, what):
	"""Runs make with a fragment of the scratch directory; returns its output lines."""
	path = os.path.join(scratch, fragment[0])
	with open(path, "w") as output:
		output.write(fragment[1])
	command = ["make", "-s"] + [word.replace("@FRAGMENT@", path) for word in arguments]
	result = subprocess.run(command, capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=300)
	if result.returncode != 0:
		raise SystemExit("license-inventory: make failed for %s:\n%s" % (what, result.stderr[-2000:]))
	return result.stdout.splitlines()


def tree_path(path):
	"""A source's path from the tree's root (a package may name it absolutely); one outside the tree is left as it is."""
	if os.path.isabs(path):
		relative = os.path.relpath(os.path.realpath(path), os.path.realpath(ROOT))
		if relative.split(os.sep)[0] != os.pardir:
			return relative
	return path


def needed_packages(build, selected, directories):
	"""The folders of the packages the root takes with the selected ones, by the build's records."""
	rootfs_packages = load_module("rootfs_packages", ROOTFS_PACKAGES)
	names = [os.path.basename(folder.rstrip("/")) for folder in selected]
	try:
		live = rootfs_packages.live_packages(build, names)
	except (rootfs_packages.RecordError, OSError, ValueError) as error:
		raise SystemExit("license-inventory: %s" % error)
	folders = []
	for name in sorted(set(live) - set(names)):
		found = [folder for folder in directories if os.path.basename(folder.rstrip("/")) == name]
		if len(found) != 1:
			raise SystemExit("license-inventory: the needed package %s has %d directories" % (name, len(found)))
		folders.append(found[0])
	return folders


def make_dump(config, scratch, built=None):
	"""Asks make what an image of a configuration holds; returns the records."""
	config = os.path.abspath(config)
	build = os.path.join(scratch, "build")
	top = dict(line.split("|", 1) for line in run_make(
		["-C", ROOT, "-f", "Makefile", "-f", "@FRAGMENT@", "CONFIGMK=" + config, "BUILD=" + build, "zedbsd-license-top"],
		("top.mk", TOP_DUMP), scratch, config) if "|" in line)
	platform = top["platform"]
	records = run_make(
		["-C", ROOT, "-f", "mk/platform-%s/Makefile" % platform, "-f", "@FRAGMENT@", "PLATFORM=" + platform]
		+ shlex.split(top.get("export", "")) + ["zedbsd-license-platform"],
		("platform.mk", PLATFORM_DUMP), scratch, "%s (platform %s)" % (config, platform))
	image = {"programs": {}, "drivers": set(), "versions": {}, "archives": {}, "licenses": {}, "sources": {}, "kernel": set(),
		 "libc": set(), "targets": set()}
	packages = []
	directories = []
	submake = []
	root_words = []
	for line in records:
		kind, _, rest = line.partition("|")
		if kind == "package" and rest:
			packages.append(rest)
		elif kind == "directory" and rest:
			directories.append(rest)
		elif kind == "driver":
			image["drivers"].add(rest)
		elif kind == "root" and rest:
			root_words.append(rest)
		elif kind == "kernel" and rest:
			image["kernel"].add(rest)
		elif kind == "libc" and rest:
			image["libc"].add(rest)
		elif kind == "submake":
			submake = shlex.split(rest)
	# The licenses the root takes from its own lists, whichever packages it holds.
	index = 0
	while index + 1 < len(root_words):
		option = root_words[index]
		specification = root_words[index + 1]
		index += 2
		if option == "--file" and "=" in specification:
			destination, source = specification.split("=", 1)
			if destination.startswith(LICENSE_PREFIX):
				image["licenses"][destination] = tree_path(source)
	if built:
		packages += needed_packages(built, packages, directories)
	for package in packages:
		folder = package.rstrip("/")
		name = folder[len("userland/"):] if folder.startswith("userland/") else folder
		found = False
		for line in run_make(["-C", os.path.join(ROOT, folder), "-f", "Makefile", "-f", "@FRAGMENT@"] + submake + ["zedbsd-license-package"],
				     ("package.mk", PACKAGE_DUMP), scratch, folder):
			fields = line.split("|")
			if fields[0] == "target":
				image["targets"].add((fields[1].split("-")[0], name))
			elif fields[0] == "program":
				image["programs"][fields[1]] = name
				found = True
			elif fields[0] == "source":
				image["sources"].setdefault(fields[1], set()).add(tree_path(fields[2]))
			elif fields[0] == "license" and len(fields) >= 2:
				parts = fields[1].split(":", 3)
				destination = parts[0]
				source = tree_path(parts[3]) if len(parts) == 4 else ""
				if destination.startswith(LICENSE_PREFIX):
					image["licenses"][destination] = source
			elif fields[0] == "var":
				if fields[1].endswith("_VERSION"):
					image["versions"][fields[1]] = fields[2]
				elif fields[1].endswith("_ARCHIVE"):
					image["archives"][fields[1]] = fields[2]
		if not found:
			# A package that lists no program (data, fonts) is named by its folder.
			image["programs"][os.path.basename(name)] = name
	return image


def merge(images):
	"""The union of several images (the release is every configuration's packages)."""
	union = {"programs": {}, "drivers": set(), "versions": {}, "archives": {}, "licenses": {}, "sources": {}, "kernel": set(),
		 "libc": set(), "targets": set()}
	for image in images:
		union["programs"].update(image["programs"])
		union["drivers"] |= image["drivers"]
		union["versions"].update(image["versions"])
		union["archives"].update(image["archives"])
		union["licenses"].update(image["licenses"])
		for program, sources in image["sources"].items():
			union["sources"].setdefault(program, set()).update(sources)
		union["kernel"] |= image["kernel"]
		union["libc"] |= image["libc"]
		union["targets"] |= image["targets"]
	return union


def spdx_lines(path):
	"""The SPDX license expressions of a source file (empty for none or an unreadable file)."""
	try:
		with open(os.path.join(ROOT, path), errors="replace") as source:
			text = source.read(65536)
	except OSError:
		return []
	return [match.strip().rstrip(".") for match in SPDX.findall(text)]


def built_files(image):
	"""The source files the image is built from, with the headers and includes beside them."""
	files = image["kernel"] | image["libc"]
	for sources in image["sources"].values():
		files |= sources
	folders = set(os.path.dirname(path) for path in files)
	for folder in folders:
		directory = os.path.join(ROOT, folder)
		if not os.path.isdir(directory):
			continue
		for name in os.listdir(directory):
			if name.endswith(SOURCE_SUFFIXES):
				files.add(os.path.join(folder, name))
	return sorted(path for path in files if "/tests/" not in path and os.path.isfile(os.path.join(ROOT, path)))


def foreign_copyright(path):
	"""Tells whether a source file names a copyright holder other than the project's."""
	try:
		with open(os.path.join(ROOT, path), errors="replace") as source:
			text = source.read(65536)
	except OSError:
		return False
	for line in text.splitlines():
		if "Copyright" in line and "Awe Morris" not in line:
			return True
	return False


def scan_gpl(archive):
	"""The files of an archive whose text names a GPL; returns their names (tar archives only)."""
	found = []
	try:
		with tarfile.open(archive) as tar:
			for member in tar:
				if not member.isfile() or member.size > 4 * 1024 * 1024:
					continue
				data = tar.extractfile(member).read()
				if GPL_TEXT.search(data):
					found.append(member.name)
	except (tarfile.TarError, OSError):
		return None
	return found


def resolve_tree(path):
	"""Turns a repository-relative path into an absolute one, leaving absolute paths as they are."""
	return path if os.path.isabs(path) else os.path.join(ROOT, path)


def read_indexes(image, rootfs, rootfs_licenses, problems):
	"""Reads every +LICENSE index from rootfs (when given) or from the dumped source paths."""
	dir_items = {}
	bad_dirs = set()
	missing_files = set()

	if rootfs is not None:
		if not os.path.isdir(rootfs):
			problems.append("no root tree at %s" % rootfs)
			return dir_items, bad_dirs, missing_files
		licenses_dir = os.path.join(rootfs, "usr", "share", "licenses")
		if os.path.lexists(licenses_dir):
			if rootfs_licenses.kind_of(licenses_dir) != "directory":
				problems.append("/usr/share/licenses: is not a directory")
			else:
				for name in sorted(os.listdir(licenses_dir)):
					entry = os.path.join(licenses_dir, name)
					shown_name = rootfs_licenses.shown(name)
					if rootfs_licenses.kind_of(entry) != "directory":
						problems.append("/usr/share/licenses/%s: is not a directory" % shown_name)
						continue
					items, faults = rootfs_licenses.read_directory(entry)
					for error in faults.errors:
						problems.append("/usr/share/licenses/%s: %s" % (shown_name, error))
					if faults.errors:
						bad_dirs.add(name)
					dir_items[name] = items
		# Every license file installed by the configuration must exist in the staged root.
		missing_dirs = set()
		for destination in sorted(image["licenses"]):
			disk = os.path.join(rootfs, destination.lstrip("/"))
			if not os.path.isfile(disk):
				missing_files.add(destination)
				relative = destination[len(LICENSE_PREFIX):]
				dir_name, slash, _ = relative.partition("/")
				if slash and dir_name not in dir_items and dir_name not in missing_dirs:
					missing_dirs.add(dir_name)
					problems.append("missing license directory in rootfs: /usr/share/licenses/%s" % dir_name)
				elif not slash or dir_name in dir_items:
					problems.append("missing license file in rootfs: %s" % destination)
		return dir_items, bad_dirs, missing_files

	dirs = {}
	for destination, source in sorted(image["licenses"].items()):
		relative = destination[len(LICENSE_PREFIX):]
		dir_name, slash, filename = relative.partition("/")
		if not slash or not filename:
			problems.append("/usr/share/licenses/%s: is not a directory" % relative)
			continue
		dirs.setdefault(dir_name, {})[filename] = source

	for dir_name, files_map in sorted(dirs.items()):
		if rootfs_licenses.INDEX_NAME not in files_map:
			problems.append("/usr/share/licenses/%s: no index (%s)" % (dir_name, rootfs_licenses.INDEX_NAME))
			bad_dirs.add(dir_name)
			dir_items[dir_name] = []
			continue
		index_source = resolve_tree(files_map[rootfs_licenses.INDEX_NAME])
		kinds = {filename: "file" for filename in files_map}
		empty = set()
		for filename, source in files_map.items():
			if source:
				source_path = resolve_tree(source)
				if os.path.isfile(source_path) and os.path.getsize(source_path) == 0:
					empty.add(filename)
		items, faults = rootfs_licenses.read_index_file(index_source, kinds=kinds, empty=empty)
		for error in faults.errors:
			problems.append("/usr/share/licenses/%s: %s" % (dir_name, error))
		if faults.errors:
			bad_dirs.add(dir_name)
		dir_items[dir_name] = items

	return dir_items, bad_dirs, missing_files


def path_rule_owner(rule):
	"""Returns (directory_or_None, reason_or_None) for an entry in license-components.json paths."""
	if isinstance(rule, str) or rule is None:
		return rule, None
	return rule.get("directory"), rule.get("reason")


def main():
	parser = argparse.ArgumentParser(description="The license inventory of a zedBSD image.")
	parser.add_argument("--config", action="append", required=True, help="an image configuration (repeat for a union)")
	parser.add_argument("--build", help="the build directory of the configuration, whose package records are followed")
	parser.add_argument("--rootfs", help="a staged root filesystem whose /usr/share/licenses is checked")
	parser.add_argument("--distfiles", help="the external packages' archives, searched for GPL text")
	parser.add_argument("--components", default=COMPONENTS)
	parser.add_argument("--markdown")
	parser.add_argument("--scratch", default=os.path.join(ROOT, "build", "license-inventory"))
	arguments = parser.parse_args()
	if arguments.build and len(arguments.config) != 1:
		parser.error("--build takes the build of one configuration")
	if not arguments.build:
		print("license-inventory: the packages' dependencies are not followed (no --build)", file=sys.stderr)

	# make runs in other directories, so the paths it is given are absolute.
	arguments.scratch = os.path.abspath(arguments.scratch)
	os.makedirs(arguments.scratch, exist_ok=True)
	with open(arguments.components) as table:
		rules = json.load(table)
	rootfs_licenses = load_module("rootfs_licenses", ROOTFS_LICENSES)
	built = os.path.abspath(arguments.build) if arguments.build else None
	image = merge([make_dump(config, arguments.scratch, built) for config in arguments.config])
	problems = []

	# Read the +LICENSE indexes from --rootfs or from the dumped source paths (error 6).
	dir_items, bad_dirs, missing_files = read_indexes(image, arguments.rootfs, rootfs_licenses, problems)

	# Every required directory must be present (error 3).
	for dir_name in sorted(rules.get("directories", {})):
		if dir_name not in dir_items:
			problems.append("missing required license directory: %s" % dir_name)

	# Firmware packages with no sources must install their license directory.
	for program, package in sorted(image["programs"].items()):
		if package.startswith("firmware/") and not image["sources"].get(program) and program not in dir_items:
			problems.append("unlisted external package: %s (%s)" % (program, package))

	# Every built source with a non-Zlib SPDX line or third-party copyright must match "paths" (error 1),
	# and its covering license directory must be in the image (error 2).
	path_rules = sorted(rules.get("paths", {}).items(), key=lambda item: (-len(item[0]), item[0]))
	foreign = {}
	unlabeled = []
	header_notes = []
	seen_header_reasons = set()
	for path in built_files(image):
		expressions = spdx_lines(path)
		is_foreign = foreign_copyright(path)
		matched = next(((prefix, rule) for prefix, rule in path_rules if path.startswith(prefix)), None)
		owner = None
		if matched is not None:
			owner, reason = path_rule_owner(matched[1])
			if owner is not None and owner not in dir_items:
				problems.append("missing license directory %s for source: %s" % (owner, path))
			elif owner is None and reason and reason not in seen_header_reasons:
				seen_header_reasons.add(reason)
				header_notes.append((matched[0], reason))
		else:
			non_zlib = [expression for expression in expressions if expression != "Zlib"]
			if non_zlib:
				problems.append("uncovered %s source: %s" % (", ".join(non_zlib), path))
			elif is_foreign:
				problems.append("uncovered third-party copyright source: %s" % path)
			elif not expressions:
				unlabeled.append(path)
		for expression in expressions:
			if expression == "Zlib":
				continue
			label = owner if (matched is not None and owner is not None) else ("(header)" if matched is not None else None)
			foreign.setdefault((label, expression), []).append(path)

	# Version checks against the index items' names and make *_VERSION variables (errors 4 and 5).
	items_by_name = {}
	for dir_name, items in sorted(dir_items.items()):
		for item in items:
			items_by_name.setdefault(item["name"], []).append((dir_name, item))
	version_mismatches = set()
	for item_name, variable_name in sorted(rules.get("versions", {}).items()):
		matches = items_by_name.get(item_name, [])
		variable_present = variable_name in image["versions"]
		if len(matches) > 1:
			problems.append("duplicate index item for %s: found %d times" % (item_name, len(matches)))
			for dir_name, _ in matches:
				version_mismatches.add((dir_name, item_name))
		elif len(matches) == 0:
			if variable_present:
				problems.append("version item %s is not in indexes (%s=%s)" % (item_name, variable_name, image["versions"][variable_name]))
		else:
			dir_name, item = matches[0]
			if not variable_present:
				problems.append("missing version variable %s for %s (%s)" % (variable_name, item_name, dir_name))
				version_mismatches.add((dir_name, item_name))
			elif item.get("version", "") != image["versions"][variable_name]:
				problems.append("version mismatch for %s (%s): index has %r, %s is %r" % (
					item_name, dir_name, item.get("version", ""), variable_name, image["versions"][variable_name]))
				version_mismatches.add((dir_name, item_name))

	# GPL-family directories and recorded decisions.
	decisions = rules.get("decisions", {})
	dir_status = {}
	for dir_name, items in sorted(dir_items.items()):
		decision = decisions.get(dir_name)
		has_gpl = any(GPL_LICENSE.search(item.get("license", "")) for item in items)
		if has_gpl and (not decision or decision.get("status") not in ("decision", "decided")):
			problems.append("GPL-family component without a decision: %s" % dir_name)
			dir_status[dir_name] = "gap"
		elif decision:
			status = decision.get("status", "ok")
			if status == "decision":
				problems.append("decision pending: %s" % dir_name)
			elif status == "decided" and not decision.get("decision"):
				problems.append("decided without the decision's source: %s" % dir_name)
			dir_status[dir_name] = status
		else:
			dir_status[dir_name] = "ok"

	# The external archives' GPL text, when --distfiles is given.
	gpl_files = {}
	if arguments.distfiles:
		for archive_var, archive in sorted(image["archives"].items()):
			if not archive or not re.search(r"\.tar(\.[a-z0-9]+)?$|\.tgz$", archive):
				continue
			path = os.path.join(arguments.distfiles, archive)
			label = archive_var[:-len("_ARCHIVE")] if archive_var.endswith("_ARCHIVE") else archive_var
			if not os.path.isfile(path):
				gpl_files[label] = None
			else:
				gpl_files[label] = scan_gpl(path)

	# Markdown rows: zedbsd first, then sorted by directory name.
	ordered_dirs = sorted(dir_items.keys(), key=lambda name: (0 if name == "zedbsd" else 1, name))
	rows = []
	for dir_name in ordered_dirs:
		for item in dir_items[dir_name]:
			notices = [LICENSE_PREFIX + dir_name + "/" + filename for filename in item.get("files", [])]
			missing = [notice for notice in notices if notice in missing_files]
			status = dir_status.get(dir_name, "ok")
			if dir_name in bad_dirs or missing or (dir_name, item["name"]) in version_mismatches:
				status = "gap"
			rows.append((dir_name, item, notices, missing, status))

	lines = ["# zedBSD image license inventory", "",
		 "Generated by `mk/tools/release/license-inventory.py` from %s." % ", ".join("`%s`" % config for config in arguments.config),
		 "%d userland packages, %d kernel options, %d license files under /usr/share/licenses." %
		 (len(image["programs"]), len(image["drivers"]), len(image["licenses"])), "",
		 "| Component | Version | License | Notices in the image | Status |", "| --- | --- | --- | --- | --- |"]
	for dir_name, item, notices, missing, status in rows:
		notice_text = "<br>".join("`%s`%s" % (notice, " (missing)" if notice in missing else "") for notice in notices) or "—"
		lines.append("| %s | %s | %s | %s | %s |" % (
			item.get("name") or dir_name, item.get("version") or "—", item.get("license") or "—", notice_text, status))

	notes = []
	for dir_name, description in sorted(rules.get("directories", {}).items()):
		if dir_name in dir_items:
			notes.append("- **%s**: %s" % (dir_name, description))
	for prefix, reason in header_notes:
		notes.append("- **%s**: %s" % (prefix, reason))
	for dir_name, item, _, _, _ in rows:
		if item.get("note"):
			notes.append("- **%s (%s)**: %s" % (item["name"], dir_name, item["note"]))
	if notes:
		lines += ["", "## Notes", ""] + notes

	lines += ["", "## Sources under other licenses than Zlib", "", "| Component | License | Files |", "| --- | --- | --- |"]
	for (owner, expression), paths in sorted(foreign.items(), key=lambda item: (str(item[0][0]), item[0][1])):
		lines.append("| %s | %s | %d (%s) |" % (owner or "**none**", expression, len(paths), ", ".join(sorted(set(os.path.dirname(p) for p in paths)))))
	lines += ["", "%d built source files of the project carry no SPDX line and no other copyright (listed in the run's output)." % len(unlabeled)]
	if arguments.distfiles:
		lines += ["", "## GPL text in the external archives", "", "| Component | Files naming a GPL |", "| --- | --- |"]
		for identifier, found in sorted(gpl_files.items()):
			if found is None:
				lines.append("| %s | archive not found |" % identifier)
			else:
				lines.append("| %s | %d%s |" % (identifier, len(found), (": " + ", ".join(found[:6]) + (" ..." if len(found) > 6 else "")) if found else ""))
	lines += ["", "## Open items", ""]
	lines += ["- " + problem for problem in problems] or ["- none"]
	text = "\n".join(lines) + "\n"
	if arguments.markdown:
		with open(arguments.markdown, "w") as output:
			output.write(text)
	else:
		sys.stdout.write(text)

	for path in unlabeled:
		print("license-inventory: no SPDX line: %s" % path, file=sys.stderr)
	for problem in problems:
		print("license-inventory: %s" % problem, file=sys.stderr)
	print("license-inventory: %d components, %d open items" % (len(rows), len(problems)), file=sys.stderr)
	return 1 if problems else 0


if __name__ == "__main__":
	sys.exit(main())
