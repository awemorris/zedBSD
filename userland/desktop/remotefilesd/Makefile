# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# remotefilesd: the daemon of Remote Files, which keeps the servers of a user
# connected and shows each as a folder under ~/Servers
# (docs/architecture/remote-files.md).  The compositor starts it while
# ~/.local/share/keiland/remote/held exists.  Its source files are those of
# userland/desktop/remotefiles, with the command; one directory has one package.

REMOTEFILESD_DIR := userland/desktop/remotefiles

# The mount is read-only: no child gives the mount a directory for unsent
# changes (edit.c, change.c), so nothing is written to a server yet.
REMOTEFILESD_SOURCES := \
	$(REMOTEFILESD_DIR)/daemon-main.c \
	$(REMOTEFILESD_DIR)/daemon.c \
	$(REMOTEFILESD_DIR)/children.c \
	$(REMOTEFILESD_DIR)/requests.c \
	$(REMOTEFILESD_DIR)/words.c \
	$(REMOTEFILESD_DIR)/child.c \
	$(REMOTEFILESD_DIR)/servers.c \
	$(REMOTEFILESD_DIR)/wire.c \
	$(REMOTEFILESD_DIR)/names.c \
	$(REMOTEFILESD_DIR)/target.c \
	$(REMOTEFILESD_DIR)/mount.c \
	$(REMOTEFILESD_DIR)/folder.c \
	$(REMOTEFILESD_DIR)/server.c \
	$(REMOTEFILESD_DIR)/work.c \
	$(REMOTEFILESD_DIR)/node.c \
	$(REMOTEFILESD_DIR)/call.c \
	$(REMOTEFILESD_DIR)/content.c \
	$(REMOTEFILESD_DIR)/cache.c \
	$(REMOTEFILESD_DIR)/cache-map.c \
	$(REMOTEFILESD_DIR)/units.c \
	$(REMOTEFILESD_DIR)/edit.c \
	$(REMOTEFILESD_DIR)/edit-hash.c \
	$(REMOTEFILESD_DIR)/change.c \
	$(REMOTEFILESD_DIR)/change-send.c \
	$(REMOTEFILESD_DIR)/change-file.c \
	$(REMOTEFILESD_DIR)/change-units.c \
	$(REMOTEFILESD_DIR)/change-reconcile.c \
	$(REMOTEFILESD_DIR)/backends.c \
	$(REMOTEFILESD_DIR)/sftp.c \
	$(REMOTEFILESD_DIR)/sftp-write.c \
	$(REMOTEFILESD_DIR)/sftp-request.c \
	$(REMOTEFILESD_DIR)/sftp-session.c \
	$(REMOTEFILESD_DIR)/sftp-connect.c \
	$(REMOTEFILESD_DIR)/smb.c \
	$(REMOTEFILESD_DIR)/smb-read.c \
	$(REMOTEFILESD_DIR)/smb-write.c \
	$(REMOTEFILESD_DIR)/smb-browse.c \
	$(REMOTEFILESD_DIR)/smb-connect.c \
	$(REMOTEFILESD_DIR)/smb-link.c \
	$(REMOTEFILESD_DIR)/link.c

# The parts of libuserfs, of the control socket and of JSON.
REMOTEFILESD_SOURCES += \
	userland/base/libuserfs/session.c \
	userland/base/libuserfs/answer.c \
	userland/base/libuserfs/list.c \
	userland/desktop/libonline/control.c \
	userland/desktop/libonline/json.c \
	userland/desktop/mediastorage/json.c

# The SMB client and the NTLM sign-in it uses, from their own source lists.
include $(REPO_ROOT)/userland/base/libsmbclient/sources.mk
include $(REPO_ROOT)/userland/base/libntlm/sources.mk
REMOTEFILESD_SOURCES += \
	$(LIBSMBCLIENT_SOURCES) \
	$(LIBNTLM_SOURCES)

# The SSH client of ssh: every library module (ssh-*.c other than the programs'
# own) with its client engine and the SFTP client.  The files are found from
# REPO_ROOT, since this make runs in the package's directory.
REMOTEFILESD_SSH_DIR := userland/base/ssh
remotefilesd_ssh_files = $(sort $(patsubst $(REPO_ROOT)/%,%,$(wildcard $(REPO_ROOT)/$(REMOTEFILESD_SSH_DIR)/$(1))))
REMOTEFILESD_SSH_MODULES := $(filter-out %-main.c $(REMOTEFILESD_SSH_DIR)/ssh-client-%.c,$(call remotefilesd_ssh_files,ssh-*.c))

REMOTEFILESD_SOURCES += \
	$(REMOTEFILESD_SSH_DIR)/ssh-client-engine.c \
	$(REMOTEFILESD_SSH_DIR)/sftp-client.c \
	$(REMOTEFILESD_SSH_MODULES)

$(eval $(call USERLAND_PACKAGE,remotefilesd,remotefilesd - Remote Files daemon,*,n,basic,$(REMOTEFILESD_SOURCES),y,desktop,desktop/remotefilesd,desktop/libwayland desktop/libkeiland base/libcrypto,0755,program,,,usr/libexec))
