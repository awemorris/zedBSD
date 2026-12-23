# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Rebuild Tracking
#
# Objects follow the compile flags and the headers they include.  This file
# is read after the platform's makefiles, which define the object lists and
# the compile flags it refers to.
#

################################################
# Kernel
################################################

# The kernel objects follow the compile flags: a change of the
# configuration rebuilds them.  The stamp is written every time and
# replaced only when the flags change.
KERN_FLAGS_STAMP := $(BUILD)/.kernel-flags

# The kernel objects also follow the headers they include: the
# compiler writes each object's header list beside it, and the next
# run reads them.
KERN_CFLAGS += -MMD -MP

.PHONY: FORCE_KERN_FLAGS
FORCE_KERN_FLAGS:
$(KERN_FLAGS_STAMP): FORCE_KERN_FLAGS
	@mkdir -p $(dir $@)
	@printf '%s\n' '$(KERN_CPPFLAGS) $(KERN_CFLAGS)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi

$(VMUNIX_OBJS): $(KERN_FLAGS_STAMP)

-include $(VMUNIX_OBJS:.o=.d)

################################################
# libc
################################################

# Every libc object the platform's libc.mk lists: libc, libm, libutil,
# the compiler runtime and the LLVM builtins, static and dynamic.
LIBC_TRACKED_OBJS := $(sort $(filter $(LIBC_OBJ_DIR)/%.o,\
	$(foreach list,$(filter %_OBJS,$(.VARIABLES)),$($(list)))))

# The libc objects follow the compile flags, as the kernel's do.  The
# kernel's make and the packages' make run at the same time and both check
# the stamp, so each writes its own temporary file.
LIBC_FLAGS_STAMP := $(BUILD)/.libc-flags
LIBC_TRACKED_FLAGS = $(foreach flags,$(sort $(filter %LIBC_STATIC_CFLAGS %LIBC_DYNAMIC_CFLAGS,$(.VARIABLES))),$($(flags)))

.PHONY: FORCE_LIBC_FLAGS
FORCE_LIBC_FLAGS:
$(LIBC_FLAGS_STAMP): FORCE_LIBC_FLAGS
	@mkdir -p $(dir $@)
	@tmp=$@.tmp.$$$$; \
	printf '%s\n' '$(LIBC_TRACKED_FLAGS)' > $$tmp; \
	if cmp -s $$tmp $@; then rm -f $$tmp; else mv -f $$tmp $@; fi

$(LIBC_TRACKED_OBJS): $(LIBC_FLAGS_STAMP)

# The libc objects also follow the headers they include.
$(LIBC_TRACKED_OBJS): CC += -MMD -MP

-include $(LIBC_TRACKED_OBJS:.o=.d)

################################################
# Sysroot
################################################

# A platform without a C library has no sysroot.
ifneq ($(HEADERS_INSTALLED_STAMP),)

# The sysroot, which the root's development files are copied from, has the
# public headers of the tree and no others.  Installing them again takes
# away none that the tree no longer has, so the list of them is kept, and a
# change of it takes away the rest first.  kern-build-id.h is the top-level
# build's own.  The kernel's make and the packages' make run at the same
# time and both check the list, so each writes its own temporary file.
SYSROOT_HEADERS_LIST := $(SYSROOT)/.headers-list
SYSROOT_HEADERS := kern-build-id.h \
	$(patsubst include/libc/%,%,$(filter include/libc/%,$(PUBLIC_HEADERS))) \
	$(patsubst include/%,%,$(filter include/uapi/%,$(PUBLIC_HEADERS)))

.PHONY: FORCE_SYSROOT_HEADERS
FORCE_SYSROOT_HEADERS:
$(SYSROOT_HEADERS_LIST): FORCE_SYSROOT_HEADERS
	@mkdir -p $(SYSROOT_INC)
	@tmp=$@.tmp.$$$$; \
	printf '%s\n' $(SYSROOT_HEADERS) | LC_ALL=C sort > $$tmp; \
	if cmp -s $$tmp $@; then rm -f $$tmp; else \
		(cd $(SYSROOT_INC) && find . -type f) | sed 's|^\./||' | LC_ALL=C sort | \
			LC_ALL=C comm -23 - $$tmp | while read -r header; do \
				rm -f "$(SYSROOT_INC)/$$header"; \
			done; \
		find $(SYSROOT_INC) -mindepth 1 -depth -type d -exec rmdir {} \; 2>/dev/null; \
		mv -f $$tmp $@; \
	fi

$(HEADERS_INSTALLED_STAMP): $(SYSROOT_HEADERS_LIST)

endif

################################################
# Packages
################################################

# The packages compile against the sysroot (its headers and libraries), so
# none of them starts before the sysroot is complete, however the build
# was asked for: "programs", a package's stamp (also one another package
# needs, which is not among the selected ones) or a package's own target.
ALL_PROGRAM_STAMPS := $(foreach d,$(ALL_PROGRAM_DIRS),$(BUILD)/packages/$(notdir $(patsubst %/,%,$(d)))/.stamp)

$(ALL_PROGRAM_STAMPS) $(ALL_PROGRAM_DIRS) $(patsubst %/,%,$(ALL_PROGRAM_DIRS)): | $(SYSROOT_COMPLETE_STAMP)

# A change to an installed header makes each package's own make run, which
# rebuilds only the objects that include it.
$(ALL_PROGRAM_STAMPS): $(HEADERS_INSTALLED_STAMP)
