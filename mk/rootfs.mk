# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

ROOTFS_DIRECTORIES := \
	bin sbin lib etc var root home dev boot run \
	usr/bin usr/sbin usr/lib usr/libexec usr/share share var/empty etc/ssh etc/service.d etc/keiland \
	var/spool var/spool/cron var/spool/at

ROOTFS_STICKY_DIRECTORIES := \
	tmp shm var/mail var/tmp

ROOTFS_ACCOUNT_INPUTS := \
	userland/base/etc/passwd \
	userland/base/etc/group \
	userland/base/etc/shadow \
	userland/base/etc/passkey \
	userland/base/etc/services \
	userland/base/etc/protocols \
	userland/base/etc/hosts \
	userland/base/etc/fstab \
	userland/base/etc/rc.conf \
	userland/base/etc/net.conf

ROOTFS_ACCOUNT_FILES := \
	--file /etc/passwd=userland/base/etc/passwd \
	--file /etc/group=userland/base/etc/group \
	--file /etc/shadow=userland/base/etc/shadow \
	--file /etc/passkey=userland/base/etc/passkey \
	--file /etc/services=userland/base/etc/services \
	--file /etc/protocols=userland/base/etc/protocols \
	--file /etc/hosts=userland/base/etc/hosts \
	--file /etc/fstab=userland/base/etc/fstab \
	--file /etc/rc.conf=userland/base/etc/rc.conf \
	--file /etc/net.conf=userland/base/etc/net.conf \
	--mode /etc/passwd=0644 --mode /etc/group=0644 \
	--mode /etc/shadow=0400 --mode /etc/passkey=0600 --mode /etc/services=0644 --mode /etc/protocols=0644 \
	--mode /etc/hosts=0644 --mode /etc/fstab=0644 --mode /etc/rc.conf=0644 \
	--mode /etc/net.conf=0644

# The spools of cron tables and at jobs belong to root alone: crontab and at
# are set-user-ID root and write them, and cron reads them.  The image's
# inodes are root:wheel, and the wheel group has users in it.
ROOTFS_SPOOL_FILES := \
	--mode /var/spool/cron=0700 \
	--mode /var/spool/at=0700

ROOTFS_SERVICE_INPUTS := \
	$(wildcard userland/base/init/services/*) \
	userland/base/init/make-homes \
	userland/base/bootlog/service \
	userland/base/netclock/service \
	userland/base/audiod/audiod.service \
	userland/base/volumed/volumed.service \
	userland/base/bluetoothd/bluetoothd.service \
	userland/desktop/sessiond/greeter.service

ROOTFS_SERVICE_FILES := \
	$(foreach s,$(wildcard userland/base/init/services/*),--file /etc/service.d/$(notdir $(s))=$(s) --mode /etc/service.d/$(notdir $(s))=0644) \
	--file /usr/libexec/make-homes=userland/base/init/make-homes --mode /usr/libexec/make-homes=0755 \
	--file /etc/service.d/bootlog=userland/base/bootlog/service --mode /etc/service.d/bootlog=0644 \
	--file /etc/service.d/netclock=userland/base/netclock/service --mode /etc/service.d/netclock=0644 \
	--file /etc/service.d/audiod=userland/base/audiod/audiod.service --mode /etc/service.d/audiod=0644 \
	--file /etc/service.d/volumed=userland/base/volumed/volumed.service --mode /etc/service.d/volumed=0644 \
	--file /etc/service.d/bluetoothd=userland/base/bluetoothd/bluetoothd.service --mode /etc/service.d/bluetoothd=0644 \
	$(if $(filter y,$(CONFIG_GRAPHICAL_LOGIN)),--file /etc/service.d/greeter=userland/desktop/sessiond/greeter.service --mode /etc/service.d/greeter=0644) \
	$(if $(filter y,$(CONFIG_GRAPHICAL_LOGIN)),--file /etc/keiland/session=userland/desktop/sessiond/session.sh --mode /etc/keiland/session=0755) \
	$(if $(filter y,$(CONFIG_GRAPHICAL_LOGIN)),--file /etc/keiland/autologin=userland/desktop/sessiond/autologin --mode /etc/keiland/autologin=0644)

# The run-time loader, on a platform whose C library makes one.
ROOTFS_LD_SO := $(if $(filter %/ld.so,$(LIBC_ALL_TARGETS)),$(BUILD)/dynamic/ld.so)

ROOTFS_DYNAMIC_INPUTS := \
	$(BUILD)/dynamic/libc.so \
	$(BUILD)/dynamic/libutil.so \
	$(ROOTFS_LD_SO)

# The sysroot's rule puts these in the build directory, so one that is
# missing is there once the sysroot is complete.
$(ROOTFS_DYNAMIC_INPUTS): | $(SYSROOT_COMPLETE_STAMP)

ROOTFS_DYNAMIC_FILES := \
	--file /lib/libc.so=$(BUILD)/dynamic/libc.so \
	--file /lib/libutil.so=$(BUILD)/dynamic/libutil.so \
	$(if $(ROOTFS_LD_SO),--file /lib/ld.so=$(ROOTFS_LD_SO) --mode /lib/ld.so=0755) \
	--mode /lib/libc.so=0755 \
	--mode /lib/libutil.so=0755

# The licenses of what every image holds without any package choosing it: the
# project's own, the C library's regular expressions (TRE and musl), and the
# Unicode data in the kernel's FAT file system, each directory with its index
# (+LICENSE, licenses(5)).  A package installs the licenses and the indexes of
# what it brings itself.
ROOTFS_LICENSE_INPUTS := \
	LICENSE \
	src/libc/regex/LICENSE \
	userland/base/licenses/browser/Unicode-License-V3 \
	userland/base/licenses/zedbsd/+LICENSE \
	userland/base/licenses/libc-regex/+LICENSE \
	userland/base/licenses/unicode/+LICENSE

ROOTFS_LICENSE_FILES := \
	--file /usr/share/licenses/zedbsd/LICENSE=LICENSE \
	--file /usr/share/licenses/libc-regex/LICENSE=src/libc/regex/LICENSE \
	--file /usr/share/licenses/unicode/Unicode-License-V3=userland/base/licenses/browser/Unicode-License-V3 \
	--file /usr/share/licenses/zedbsd/+LICENSE=userland/base/licenses/zedbsd/+LICENSE \
	--file /usr/share/licenses/libc-regex/+LICENSE=userland/base/licenses/libc-regex/+LICENSE \
	--file /usr/share/licenses/unicode/+LICENSE=userland/base/licenses/unicode/+LICENSE \
	--mode /usr/share/licenses/zedbsd/LICENSE=0644 \
	--mode /usr/share/licenses/libc-regex/LICENSE=0644 \
	--mode /usr/share/licenses/unicode/Unicode-License-V3=0644 \
	--mode /usr/share/licenses/zedbsd/+LICENSE=0644 \
	--mode /usr/share/licenses/libc-regex/+LICENSE=0644 \
	--mode /usr/share/licenses/unicode/+LICENSE=0644

ROOTFS_PACKAGE_LINKS ?= \
	/usr/bin/env=/bin/env \
	/sbin/umount=mount \
	$(if $(filter curl,$(CONFIG_USERLAND_PROGRAMS)),/usr/lib/libcurl.so=libcurl.so.4)

include userland/desktop/wallpapers/Makefile

# The links of the commands to the single program (userland/base/crunch).
ifneq ($(strip $(CONFIG_USERLAND_SINGLEBINARY)),)
ROOTFS_PACKAGE_LINK_RECORDS := $(BUILD)/packages/crunch/rootfs-links
endif

# The records of the packages made so far.  A package made on its own writes
# its record and leaves its stamp alone, so the root follows the records too.
ROOTFS_PACKAGE_RECORDS := $(wildcard $(BUILD)/packages/*/root-files)

ROOTFS_CONFIG_STAMP := \
	$(BUILD)/.rootfs-config

# Files a configuration or a test puts into the root besides the platform's
# and the packages', as --file DESTINATION=SOURCE and --mode DESTINATION=MODE
# pairs.  They are put in last, so they take the place of a file of the
# same name, and the root is made again when one of their sources changes.
ROOTFS_EXTRA_FILES ?=
ROOTFS_EXTRA_INPUTS := $(foreach item,$(ROOTFS_EXTRA_FILES),\
	$(if $(findstring =,$(item)),$(wildcard $(lastword $(subst =, ,$(item))))))

ROOTFS_TARGET_SYSROOT ?= \
	$(BUILD)/sysroot

ROOTFS_DEVELOPMENT ?= $(if $(CONFIG_ROOTFS_DEVELOPMENT),$(CONFIG_ROOTFS_DEVELOPMENT),y)
ifeq ($(strip $(ROOTFS_TARGET_SYSROOT)),)
override ROOTFS_DEVELOPMENT := n
endif

ifeq ($(ROOTFS_DEVELOPMENT),y)
ROOTFS_DEVELOPMENT_INPUTS := \
	$(ROOTFS_TARGET_SYSROOT)/.zedbsd-sysroot-complete
define ROOTFS_INSTALL_DEVELOPMENT
	umask 022; mkdir -p $(1)/usr/include $(1)/usr/lib
	umask 022; cp -R $(ROOTFS_TARGET_SYSROOT)/usr/include/. $(1)/usr/include/
	umask 022; cp -R $(ROOTFS_TARGET_SYSROOT)/usr/lib/. $(1)/usr/lib/
	chmod -R u+w $(1)/usr/include $(1)/usr/lib
endef
else
ROOTFS_DEVELOPMENT_INPUTS :=
define ROOTFS_INSTALL_DEVELOPMENT
	rm -rf $(1)/usr/include $(1)/usr/lib/pkgconfig $(1)/usr/share/pkgconfig
	find $(1)/lib -maxdepth 1 \
		\( \( -type l -name '*.so' \) -o \( -type f -name '*.a' \) \) \
		-exec rm -f {} +
	test ! -d $(1)/usr/lib || find $(1)/usr/lib -maxdepth 1 \
		\( \( -type l -name '*.so' \) -o \( -type f -name '*.a' \) \) \
		-exec rm -f {} +
endef
endif

define ROOTFS_TREE_RULE
$(call ROOTFS_TREE_RULE_AT,$(1),$(2),$(3),$(or $(4),$(BUILD)/rootfs))
endef

define ROOTFS_TREE_RULE_AT
$(4)/.stamp: $(ROOTFS_CONFIG_STAMP) $(2) mk/rootfs.mk mk/tools/rootfs-packages.py mk/tools/rootfs-licenses.py \
	$(PACKAGE_INPUTS) $(PROGRAM_STAMPS) $(ROOTFS_PACKAGE_RECORDS) $(ROOTFS_DEVELOPMENT_INPUTS) $(ROOTFS_EXTRA_INPUTS)
	@rm -rf $(4)
	@umask 022; mkdir -p $(4) $(addprefix $(4)/,\
 $(ROOTFS_DIRECTORIES) $(ROOTFS_STICKY_DIRECTORIES))
	@chmod 0755 $(4) $(addprefix $(4)/,\
 $(ROOTFS_DIRECTORIES))
	@chmod 1777 $(addprefix $(4)/,\
 $(ROOTFS_STICKY_DIRECTORIES))
	@ln -s ../run $(4)/var/run
	@umask 022; printf '%s\n' '$(1)' > $(4)/lib/arch.id
	@umask 022; printf 'zedBSD ufs root v1\n' > $(4)/etc/zedbsd-root
# What the records of the packages list comes first, and the files and
# modes the lists name come after it, so that a list (the platform's, a
# package's or ROOTFS_EXTRA_FILES) decides a file both name.  Nothing else is
# taken from the build directory, where files of an earlier build may remain.
	@umask 022; $$(PYTHON) -I mk/tools/rootfs-packages.py --build $(BUILD) --root $(4) \
		$(patsubst $(BUILD)/packages/%/.stamp,%,$(PROGRAM_STAMPS))
# Every directory is 0755 (but the sticky ones) before the lists' modes,
# so that a --mode a list gives a directory stays.
	@find $(4) \( -path $(4)/tmp -o -path $(4)/shm -o -path $(4)/var/mail -o -path $(4)/var/tmp \) \
		-prune -o -type d -exec chmod 0755 {} +
	@set -e; umask 022; \
		cfg_items=""; \
		if [ -f "$$(ROOTFS_CONFIG_STAMP)" ]; then \
			cfg_items="$$$$($$(PYTHON) -c 'with open("$$(ROOTFS_CONFIG_STAMP)") as f: d=dict(p.split("=",1) for p in f.read().strip().split(";") if "=" in p); print(d.get("data","") + " " + d.get("files","") + " " + d.get("platform_files",""))')"; \
		fi; \
		for pass in file mode; do \
			set -- $$$$cfg_items $(3) $$(PACKAGE_FILES) $$(ROOTFS_EXTRA_FILES); while test $$$$# -gt 0; do \
				option=$$$$1; specification=$$$$2; shift 2; \
				path=$$$${specification%%=*}; value=$$$${specification#*=}; \
				path=$$$${path#/}; \
				test -n "$$$$path" || continue; \
				destination=$(4)/$$$$path; \
				case $$$$option in \
				--file) test "$$$$pass" = file || continue; \
					mkdir -p "$$$${destination%/*}"; cp -f "$$$$value" "$$$$destination" ;; \
				--subtree) test "$$$$pass" = file || continue; \
					test -d "$$$$value" || { \
						echo "rootfs: --subtree names no directory: $$$$value" >&2; \
						exit 2; }; \
					mkdir -p "$$$$destination"; cp -RP "$$$$value/." "$$$$destination/" ;; \
				--mode) test "$$$$pass" = mode || continue; \
					test -e "$$$$destination" || { \
						echo "rootfs: --mode names a file nothing installed: /$$$$path" >&2; \
						exit 2; }; \
					chmod "$$$$value" "$$$$destination" ;; \
				*) echo "unknown rootfs option: $$$$option" >&2; exit 2 ;; \
				esac; \
			done; \
		done
	@set -e; umask 022; \
		links=""; \
		if [ -f "$$(ROOTFS_CONFIG_STAMP)" ]; then \
			links="$$$$($$(PYTHON) -c 'with open("$$(ROOTFS_CONFIG_STAMP)") as f: d=dict(p.split("=",1) for p in f.read().strip().split(";") if "=" in p); print(d.get("links",""))')"; \
		fi; \
		for record in $$(ROOTFS_PACKAGE_LINK_RECORDS); do \
			test -f "$$$$record" || continue; \
			links="$$$$links $$$$(cat "$$$$record")"; \
		done; \
		links="$$$$links $$(ROOTFS_PACKAGE_LINKS)"; \
		for specification in $$$$links; do \
			path=$$$${specification%%=*}; target=$$$${specification#*=}; \
			path=$$$${path#/}; \
			test -n "$$$$path" || continue; \
			destination=$(4)/$$$$path; \
			mkdir -p "$$$${destination%/*}"; ln -sfn "$$$$target" "$$$$destination"; \
		done
	@$$(call ROOTFS_INSTALL_DEVELOPMENT,$(4))
# The whole root is there now, whichever list or package a file came from:
# each directory of licenses has an index (+LICENSE) that names its files.
	@$$(PYTHON) -I mk/tools/rootfs-licenses.py --root $(4)
	@umask 022; touch $$@
endef

.PHONY: FORCE_ROOTFS_CONFIG
FORCE_ROOTFS_CONFIG:

$(ROOTFS_CONFIG_STAMP): FORCE_ROOTFS_CONFIG
	@mkdir -p $(dir $@)
	@platform='$(PLATFORM)'; \
	architecture='$(ARCHITECTURE)'; \
	board='$(BOARD)'; \
	programs='$(strip $(CONFIG_USERLAND_PROGRAMS))'; \
	extra='$(strip $(ROOTFS_EXTRA_FILES))'; \
	value="platform=$$platform;architecture=$$architecture;board=$$board;programs=$$programs;extra=$$extra"; \
	if ! test -f $@ || ! grep -Fqx -- "$$value" $@; then \
		printf '%s\n' "$$value" > $@.tmp; \
		mv $@.tmp $@; \
	fi


# The programs the packages make are not among these: the root's rule takes
# them, with their modes, from the packages' records, and follows the
# packages' stamps.
ROOTFS_INPUTS ?= $(ROOTFS_ACCOUNT_INPUTS) $(ROOTFS_SERVICE_INPUTS) $(ROOTFS_DYNAMIC_INPUTS) $(ROOTFS_LICENSE_INPUTS)
ROOTFS_FILES  ?= $(ROOTFS_ACCOUNT_FILES) $(ROOTFS_SPOOL_FILES) $(ROOTFS_SERVICE_FILES) $(ROOTFS_DYNAMIC_FILES) $(ROOTFS_LICENSE_FILES)

include mk/image-packages.mk
