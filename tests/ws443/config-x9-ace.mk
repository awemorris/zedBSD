# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The configuration of the test build of the ACE audio driver: x86_64 with the
# driver enabled.  Use it with
#
#   make vmunix CONFIGMK=tests/ws443/config-x9-ace.mk
#
# The path is relative to the top of the tree.
#

PLATFORM := x86_64
ARCHITECTURE := x86_64
BOARD := pcat
VARIANT :=

CONFIG_DRIVER_PCI_ACE = y
