include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The Vulkan Video encode probe: encodes synthetic pictures through libmedia's encoder and writes the Annex-B stream to a file; --hw-only refuses the software encoder.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,vkvideo-enc-probe,Vulkan Video encode probe,x86_64,n,basic,userland/tests/vkvideo-enc-probe/main.c,y,tests,tests/vkvideo-enc-probe,desktop/libmedia,0755,program,,,bin))
