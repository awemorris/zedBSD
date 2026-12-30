# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

override ARCHITECTURE             := i386
override BOARD                    := pc98

CONFIG_KERN_SMALL_MEMORY          := y
CONFIG_ROOTFS_DEVELOPMENT         := y
CONFIG_DRIVER_FS_UFS              := y
CONFIG_KERN_NET                   := y
CONFIG_KERN_NET_ETHERNET          := y
CONFIG_KERN_NET_IPV4              := y
CONFIG_DRIVER_HID                 := y
CONFIG_DRIVER_GRAPHICS            := y
CONFIG_DRIVER_GRAPHICS_PC98       := y

#
# Userland
#

# Choose y to combine apps into a single binary.
USE_SINGLE_BINARY                 := y

# User static link.
CONFIG_USERLAND_STATIC            := y

# Base programs.
BASE_PROGS := \
	awk \
	basename \
	batch \
	bc \
	cat \
	chmod \
	chown \
	cmp \
	compress \
	cp \
	curses \
	cut \
	date \
	dd \
	df \
	dhcpc \
	diff \
	dirname \
	dmesg \
	du \
	echo \
	env \
	etc \
	expr \
	false \
	fetch \
	find \
	grep \
	gunzip \
	gzip \
	halt \
	head \
	host \
	hostname \
	ifconfig \
	install \
	join \
	kill \
	less \
	ln \
	login \
	ls \
	mkdir \
	mkfifo \
	mkfs \
	mkswap \
	mktemp \
	more \
	mv \
	nice \
	nohup \
	nslookup \
	ntpdate \
	od \
	passwd \
	ping \
	pkill \
	poweroff \
	printf \
	ps \
	pwd \
	readlink \
	realpath \
	reboot \
	renice \
	rm \
	rmdel \
	rmdir \
	route \
	sed \
	seq \
	shutdown \
	sleep \
	sort \
	split \
	ssh \
	stty \
	su \
	swapoff \
	swapon \
	sync \
	tail \
	tar \
	tee \
	terminfo \
	test \
	time \
	top \
	touch \
	tr \
	true \
	tty \
	uname \
	uncompress \
	uniq \
	unzip \
	useradd \
	userdel \
	usermod \
	vi \
	ex \
	wc \
	which \
	who \
	whoami \
	xargs \
	zcat \
	readelf \
	ranlib \
	objdump

PACKAGE_PROGS := \
	ca-certificates \
	netclock

ifneq ($(USE_SINGLE_BINARY),y)
CONFIG_USERLAND_PROGRAMS          := $(BASE_PROGS) $(PACKAGE_PROGS)
else
CONFIG_USERLAND_PROGRAMS          := $(PACKAGE_PROGS)
CONFIG_USERLAND_SINGLEBINARY      := $(BASE_PROGS)
endif

# The cc driver's machine flags for this platform, read before the command line.
ZCC_DEFAULT_TARGET_FLAGS := --target i386 -march=i386 -msoft-float
