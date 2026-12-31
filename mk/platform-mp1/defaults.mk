# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

override ARCHITECTURE             := riscv64
override BOARD                    := mp1

CONFIG_ROOTFS_DEVELOPMENT         := y
CONFIG_DRIVER_LOOP                := y
CONFIG_DRIVER_FS_UFS              := y
CONFIG_DRIVER_FS_FAT              := y
CONFIG_DRIVER_FS_OVERLAYFS        := y
CONFIG_KERN_NET                   := y
CONFIG_KERN_NET_IPV4              := y
CONFIG_KERN_NET_IPV6              := y
CONFIG_KERN_NET_ETHERNET          := y
# The common kernel code links against the HID parser.
CONFIG_DRIVER_HID                 := y

# The SD card slot, whose card holds the root when there is no ramdisk.
CONFIG_DRIVER_MP1_SDIO            := y

# The SoC's Ethernet MAC.
CONFIG_DRIVER_MP1_ETHERNET        := y

# The kernel built for an emulator's virt board instead of the SoC, so that
# the code the SoC's CPU runs can be tried without the board.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_MP1_QEMU_VIRT              := n

# The CPU flags of the userland: the harts have no compressed instructions
# and no fused multiply-add.  userland/base/package.mk writes the same flags
# itself, as it is read by another make.
MP1_USER_ARCH                     := -march=rv64g -mabi=lp64d -ffp-contract=off

# The kernel's command line, which zedbsd.cfg carries a word a line: the root
# and one hart.  The ramdisk's root and the card's root are named by their GPT
# names, which differ, as the kernel chooses no root of a name that two
# partitions have.
MP1_ROOT                           = PARTLABEL=$(if $(filter 0,$(RAMDISK_ROOT_MIB)),zedBSD-root-sd,zedBSD-root)
MP1_BOOTARGS                       = rootpart=$(MP1_ROOT) cpus=1

# The size of the small root in the initial ramdisk, or 0 for no ramdisk.
RAMDISK_ROOT_MIB                  := 16

# The size of the ramdisk's image, its root and one MiB of partition table
# at each end; it is derived and not set.
MP1_RAMDISK_MIB                    = $(if $(filter 0,$(RAMDISK_ROOT_MIB)),0,$(shell expr $(RAMDISK_ROOT_MIB) + 2))

# The list of what the small root takes from the full root.
MP1_RAMDISK_LIST                  := mk/platform-mp1/ramdisk-root.list

CONFIG_USERLAND_PROGRAMS          += \
	admin \
	ar \
	at \
	awk \
	base64 \
	basename \
	batch \
	bc \
	blkid \
	cal \
	cat \
	cflow \
	chgrp \
	chmod \
	chown \
	cksum \
	cmp \
	comm \
	compress \
	cp \
	crontab \
	csplit \
	curses \
	cut \
	cxref \
	date \
	dd \
	delta \
	df \
	dhcpc \
	diff \
	dirname \
	diskpart \
	dmesg \
	du \
	echo \
	ed \
	egrep \
	env \
	etc \
	ex \
	expand \
	expr \
	false \
	fgrep \
	file \
	find \
	fmt \
	fold \
	fuser \
	gencat \
	get \
	getconf \
	gettext \
	grep \
	gunzip \
	gzip \
	halt \
	head \
	host \
	hostname \
	iconv \
	id \
	ifconfig \
	infocmp \
	install \
	ipcrm \
	ipcs \
	join \
	kill \
	less \
	link \
	ln \
	locale \
	localedef \
	logger \
	login \
	logname \
	lp \
	lpr \
	ls \
	lsblk \
	lscpu \
	lsfd \
	lsipc \
	lsirq \
	lslocks \
	lsmem \
	lsof \
	m4 \
	make \
	man \
	mesg \
	mkdir \
	mkfifo \
	mkfs \
	mkswap \
	mktemp \
	more \
	msgfmt \
	mv \
	netclock \
	newgrp \
	ngettext \
	nice \
	nl \
	nm \
	nohup \
	nologin \
	nslookup \
	ntpdate \
	objcopy \
	objdump \
	od \
	passwd \
	paste \
	patch \
	pathchk \
	pax \
	ping \
	pkill \
	poweroff \
	pr \
	printf \
	prs \
	ps \
	pwd \
	ranlib \
	readelf \
	readlink \
	realpath \
	reboot \
	renice \
	rm \
	rmdel \
	rmdir \
	route \
	sact \
	sccs \
	sed \
	seq \
	service \
	sha256sum \
	shutdown \
	sleep \
	sort \
	split \
	stat \
	strings \
	strip \
	stty \
	su \
	sudo \
	swapoff \
	swapon \
	sync \
	tabs \
	tac \
	tail \
	talk \
	tar \
	tee \
	terminfo \
	terminfo-extra \
	test \
	tic \
	time \
	timeout \
	top \
	touch \
	tput \
	tr \
	true \
	truncate \
	tsort \
	tty \
	uname \
	uncompress \
	unexpand \
	unget \
	uniq \
	unlink \
	unzip \
	useradd \
	userdel \
	usermod \
	uudecode \
	uuencode \
	val \
	vi \
	wc \
	what \
	which \
	who \
	whoami \
	write \
	xargs \
	zcat
