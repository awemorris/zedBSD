#!/usr/bin/env python3
# zedBSD; Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""The license inventory of a zedBSD image.

For one or more image configurations (their union is the release), it asks make what the image holds -- the
userland packages selected after dependencies, the kernel options, the license files each package and the
root's own lists (mk/rootfs.mk) put under /usr/share/licenses/, the external packages' versions and the sources
the kernel, the C library and the selected programs are built from -- and checks it against
mk/tools/release/license-components.json:

  * every selected package is either the project's own (its sources say SPDX Zlib) or a listed component;
  * every non-Zlib SPDX line in the built sources lies under a component's paths;
  * every notice a present component needs is among the files the image installs (and, with --rootfs, on disk);
  * with --build, the packages that come into the root because a selected package needs them are part of the
    image too, found from the build's records as mk/tools/rootfs-packages.py finds them;
  * no component of the image is GPL-family unless it is marked as awaiting a decision ("decision", which fails
    the run until one is made) or carries the recorded decision ("decided" with its "decision" source);
  * with --distfiles, the external packages' archives are searched for GPL text (as audit-licenses.sh does).

It writes the inventory as Markdown (--markdown) and as the plain index the image could carry as
/usr/share/licenses/INDEX (--index): one line per component, "id<TAB>version<TAB>license<TAB>notice paths".
The exit status is 0 when nothing is missing, 1 when a gap, an unlisted package, an uncovered source or an
undecided GPL component remains, and 2 for a usage or make error.

  mk/tools/release/license-inventory.py --config config.mk \
      [--config OTHER-config.mk] [--build BUILD] [--rootfs BUILD/rootfs] [--distfiles build/distfiles] \
      [--markdown OUT.md] [--index OUT.txt]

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
SPDX = re.compile(r"SPDX-License-Identifier:\s*([^*\n]+?)\s*(?:\*/)?\s*$", re.M)
GPL_TEXT = re.compile(rb"GNU General Public License|GNU Lesser General Public|SPDX-License-Identifier: *L?GPL")
GPL_LICENSE = re.compile(r"\bL?GPL\b|GNU General|GNU Lesser")
SOURCE_SUFFIXES = (".c", ".S", ".h", ".inc", ".cc", ".cpp")

# The make fragments that print what an image holds, one record a line, fields split by "|". The top Makefile gives the
# platform and the variables its platform make needs, the platform make gives the packages, the kernel options and
# sources and the variables a package make needs, and each package's own make gives its programs, sources and files.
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
	@$(foreach v,$(filter STANDALONE_DATA_OUTPUTS_%,$(.VARIABLES)),$(foreach f,$($(v)),printf 'file|%s|%s\n' '$(patsubst STANDALONE_DATA_OUTPUTS_%,%,$(v))' '$(patsubst $(STANDALONE_BUILD_DIR)%,%,$(f))';))
	@$(foreach v,$(filter %_VERSION %_ARCHIVE,$(.VARIABLES)),$(if $(filter file,$(origin $(v))),printf 'var|%s|%s\n' '$(v)' '$($(v))';))
"""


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
	sys.dont_write_bytecode = True
	specification = importlib.util.spec_from_file_location("rootfs_packages", ROOTFS_PACKAGES)
	rootfs_packages = importlib.util.module_from_spec(specification)
	specification.loader.exec_module(rootfs_packages)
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
	for option, specification in zip(root_words, root_words[1:]):
		path = specification.split("=", 1)[0]
		if option == "--file" and path.startswith("/usr/share/licenses/"):
			image["licenses"][path] = "mk/rootfs.mk"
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
			elif fields[0] == "file" and fields[2].startswith("/usr/share/licenses/"):
				image["licenses"][fields[2]] = fields[1]
			elif fields[0] == "var":
				# NAME_VERSION and NAME_ARCHIVE of an external package, keyed by NAME.
				if fields[1].endswith("_VERSION"):
					image["versions"][fields[1][:-len("_VERSION")]] = fields[2]
				elif fields[1].endswith("_ARCHIVE"):
					image["archives"][fields[1][:-len("_ARCHIVE")]] = fields[2]
		if not found:
			# A package that lists no program (data, fonts) is named by its folder.
			image["programs"][os.path.basename(name)] = name
	return image


def external_key(name):
	"""The make variable stem of an external package's name (libjpeg-turbo gives LIBJPEG_TURBO)."""
	return name.upper().replace("-", "_")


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


def present(component, image):
	"""Tells whether a component is in an image."""
	when = component["when"]
	if when == "always":
		return True
	kind, _, name = when.partition(":")
	if kind == "program":
		if name not in image["programs"]:
			return False
		# A component of one architecture: the program's code for the others does not have it.
		architecture = component.get("arch")
		return architecture is None or (architecture, image["programs"][name]) in image["targets"]
	if kind == "driver":
		return name in image["drivers"]
	return False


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


def main():
	parser = argparse.ArgumentParser(description="The license inventory of a zedBSD image.")
	parser.add_argument("--config", action="append", required=True, help="an image configuration (repeat for a union)")
	parser.add_argument("--build", help="the build directory of the configuration, whose package records are followed")
	parser.add_argument("--rootfs", help="a staged root filesystem whose /usr/share/licenses is checked")
	parser.add_argument("--distfiles", help="the external packages' archives, searched for GPL text")
	parser.add_argument("--components", default=COMPONENTS)
	parser.add_argument("--markdown")
	parser.add_argument("--index")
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
		components = json.load(table)["components"]
	built = os.path.abspath(arguments.build) if arguments.build else None
	image = merge([make_dump(config, arguments.scratch, built) for config in arguments.config])
	problems = []

	# The components the image holds, and the packages they cover.
	chosen = [component for component in components if present(component, image)]
	covered = set()
	for component in chosen:
		kind, _, name = component["when"].partition(":")
		if kind == "program":
			covered.add(name)

	# The project's own packages: their sources are Zlib (a package without sources is data or a program of the tree).
	own = sorted(program for program in image["programs"] if program not in covered)
	for program in own:
		package = image["programs"][program]
		if package.startswith("firmware/"):
			if not image["sources"].get(program):
				problems.append("unlisted external package: %s (%s)" % (program, package))

	# Every non-Zlib SPDX line of the built sources under a present component's paths.
	licensed_paths = [(prefix, component["id"]) for component in chosen for prefix in component["paths"]]
	foreign = {}
	unlabeled = []
	for path in built_files(image):
		expressions = spdx_lines(path)
		owner = next((identifier for prefix, identifier in licensed_paths if path.startswith(prefix)), None)
		if not expressions:
			# A file under a component's paths is that component's; another with someone else's copyright is a gap.
			if owner is None and foreign_copyright(path):
				problems.append("uncovered third-party text without SPDX: %s" % path)
			elif owner is None:
				unlabeled.append(path)
			continue
		for expression in expressions:
			if expression == "Zlib":
				continue
			foreign.setdefault((owner, expression), []).append(path)
			if owner is None:
				problems.append("uncovered %s source: %s" % (expression, path))

	# The notices each present component needs, in the image (and on disk).
	rows = []
	for component in chosen:
		version = component["version"]
		if version.startswith("ext:"):
			version = image["versions"].get(external_key(version[4:]), "?")
		# Missing from what the packages install, or from the root when it is given.
		missing = [notice for notice in component["notices"]
			   if notice not in image["licenses"]
			   or (arguments.rootfs and not os.path.isfile(os.path.join(arguments.rootfs, notice.lstrip("/"))))]
		status = component.get("status", "ok")
		if missing:
			status = "gap"
			for notice in missing:
				problems.append("missing notice of %s: %s" % (component["id"], notice))
		if GPL_LICENSE.search(component["license"]) and component.get("status") not in ("decision", "decided"):
			problems.append("GPL-family component without a decision: %s" % component["id"])
		if component.get("status") == "decision":
			problems.append("decision pending: %s (%s)" % (component["id"], component["license"]))
		if component.get("status") == "decided" and not component.get("decision"):
			problems.append("decided without the decision's source: %s" % component["id"])
		rows.append((component, version, status, missing))

	# Notices the image installs that no component names (kept, but listed).
	named = set(notice for component in chosen for notice in component["notices"])
	stray = sorted(notice for notice in image["licenses"] if notice not in named)

	# The external archives' GPL text, as audit-licenses.sh reports it.
	gpl_files = {}
	if arguments.distfiles:
		for component in chosen:
			if not component["version"].startswith("ext:"):
				continue
			archive = image["archives"].get(external_key(component["version"][4:]))
			if not archive or not re.search(r"\.tar(\.[a-z0-9]+)?$|\.tgz$", archive):
				continue
			path = os.path.join(arguments.distfiles, archive)
			if not os.path.isfile(path):
				gpl_files[component["id"]] = None
				continue
			gpl_files[component["id"]] = scan_gpl(path)

	# The Markdown inventory.
	lines = ["# zedBSD image license inventory", "",
		 "Generated by `mk/tools/release/license-inventory.py` from %s." % ", ".join("`%s`" % config for config in arguments.config),
		 "%d userland packages, %d kernel options, %d license files under /usr/share/licenses." %
		 (len(image["programs"]), len(image["drivers"]), len(image["licenses"])), "",
		 "| Component | Version | License | Notices in the image | Status |", "| --- | --- | --- | --- | --- |"]
	for component, version, status, missing in rows:
		notices = "<br>".join("`%s`%s" % (notice, " (missing)" if notice in missing else "") for notice in component["notices"]) or "—"
		lines.append("| %s | %s | %s | %s | %s |" % (component["name"], version or "—", component["license"], notices, status))
	lines += ["", "## Notes", ""]
	for component, version, status, missing in rows:
		if component["note"]:
			lines.append("- **%s**: %s" % (component["id"], component["note"]))
	lines += ["", "## Sources under other licenses than Zlib", "", "| Component | License | Files |", "| --- | --- | --- |"]
	for (owner, expression), paths in sorted(foreign.items(), key=lambda item: (str(item[0][0]), item[0][1])):
		lines.append("| %s | %s | %d (%s) |" % (owner or "**none**", expression, len(paths), ", ".join(sorted(set(os.path.dirname(p) for p in paths)))))
	lines += ["", "%d built source files of the project carry no SPDX line and no other copyright (listed in the run's output)." % len(unlabeled)]
	if stray:
		lines += ["", "License files no component names: " + ", ".join("`%s`" % notice for notice in stray)]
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

	# The plain index the image could carry.
	if arguments.index:
		with open(arguments.index, "w") as output:
			for component, version, status, missing in rows:
				output.write("%s\t%s\t%s\t%s\n" % (component["id"], version or "-", component["license"], " ".join(component["notices"]) or "-"))

	# The unlabeled files and the problems, for the log.
	for path in unlabeled:
		print("license-inventory: no SPDX line: %s" % path, file=sys.stderr)
	for problem in problems:
		print("license-inventory: %s" % problem, file=sys.stderr)
	print("license-inventory: %d components, %d open items" % (len(rows), len(problems)), file=sys.stderr)
	return 1 if problems else 0


if __name__ == "__main__":
	sys.exit(main())
