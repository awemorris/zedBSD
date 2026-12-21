# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
include $(dir $(lastword $(MAKEFILE_LIST)))../../package.mk

LLVM_RUNTIME_LICENSE_DATA := \
	/usr/share/licenses/llvm/LICENSE.TXT=build/llvm/share/licenses/llvm/LICENSE.TXT

# Every platform's programs link the runtime of its own (libzedbsd-builtins.a),
# not LLVM compiler-rt builtins. The Apache 2.0 WITH LLVM-exception notice stays
# in the distributed root filesystem, where the same notice also travels with
# the host-tool cache itself, until the package is retired.
$(eval $(call USERLAND_PACKAGE,llvm-runtime-license,LLVM runtime license,\
	i386 pc98 x86_64 rpi4 rpi5,n,data,,n,base,base/licenses/llvm-runtime,,,data,\
	$(LLVM_RUNTIME_LICENSE_DATA)))
