# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# PowerPC Mac (64-bit) defaults
#
# The PowerMac G5 with the PowerPC 970: big-endian, the ELFv2 ABI.  The
# drivers are the PowerPC Mac's (mk/platform-macppc32): the PCI host and
# its USB controllers, the I/O controller's ATA, the power manager's
# keyboard, the built-in Ethernet.  The programs are the PowerPC Mac's
# without the Noct language, whose JIT takes the 64-bit PowerPC for the
# ELFv1 ABI.
#

override ARCHITECTURE             := ppc64
override BOARD                    := macppc64

CONFIG_ROOTFS_DEVELOPMENT         := y
CONFIG_BOOT_SPLASH                := n
CONFIG_QUIET_BOOT                 := n
CONFIG_GRAPHICAL_LOGIN            := n

CONFIG_DRIVER_PCI                 := y
CONFIG_DRIVER_USB                 := y
CONFIG_DRIVER_LOOP                := y
CONFIG_DRIVER_RAMDISK             := y
CONFIG_DRIVER_FS_UFS              := y
CONFIG_DRIVER_FS_FAT              := y
CONFIG_DRIVER_FS_OVERLAYFS        := y
CONFIG_KERN_NET                   := y
CONFIG_KERN_NET_IPV4              := y
CONFIG_KERN_NET_IPV6              := y
CONFIG_KERN_NET_ETHERNET          := y
CONFIG_KERN_NET_WIFI              := y
CONFIG_DRIVER_USB_CDC_NCM         := y
CONFIG_DRIVER_USB_CDC_ECM         := y
CONFIG_DRIVER_USB_RTL815X         := y
CONFIG_DRIVER_USB_RTL8822BU       := y
CONFIG_DRIVER_GRAPHICS            := y
CONFIG_DRIVER_GRAPHICS_BOOTLFB    := y
CONFIG_DRIVER_AUDIO               := y
CONFIG_DRIVER_HID                 := y
CONFIG_DRIVER_USB                 := y
CONFIG_DRIVER_PCI_OHCI            := y
CONFIG_DRIVER_PCI_EHCI            := y
CONFIG_DRIVER_USB_HUB             := y
CONFIG_DRIVER_USB_HID             := y
CONFIG_DRIVER_USB_STORAGE         := y
CONFIG_DRIVER_I2C                 := y
CONFIG_KERN_THERMAL               := y

CONFIG_USERLAND_PROGRAMS          += \
	account-admin \
	admin \
	ar \
	at \
	audiod \
	awk \
	base64 \
	basename \
	batch \
	bc \
	blkid \
	bluetoothd \
	bootlog \
	bt \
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
	efiboot \
	egrep \
	env \
	etc \
	expand \
	expr \
	false \
	fetch \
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
	gpu \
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
	libz \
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
	lspci \
	lsusb \
	m4 \
	mail-deliver \
	mailx \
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
	readelf \
	ranlib \
	objdump \
	nohup \
	nslookup \
	ntpdate \
	objcopy \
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
	ssh \
	stat \
	strings \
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
	terminfo-extra \
	terminfo \
	test \
	thermal \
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
	ex \
	volumed \
	wc \
	what \
	which \
	who \
	whoami \
	write \
	xargs \
	xzed \
	zcat \
	zshell \
	zterm \
	zwm \
	libcrypto \
	libssl \
	ca-certificates

# The cc driver's machine flags for this platform, read before the command line.
ZCC_DEFAULT_TARGET_FLAGS := --target ppc64 -mcpu=970 -mno-altivec
