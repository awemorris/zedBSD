# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

override ARCHITECTURE             := x86_64
override BOARD                    := pcat

CONFIG_ROOTFS_DEVELOPMENT         := y
CONFIG_BOOT_SPLASH                := n
CONFIG_QUIET_BOOT                 := n
CONFIG_GRAPHICAL_LOGIN            := y

CONFIG_DRIVER_PCI                 := y
CONFIG_DRIVER_USB                 := y
CONFIG_DRIVER_PCI_NVME            := y
CONFIG_DRIVER_PCI_AHCI            := y
CONFIG_DRIVER_PCI_VMD             := y
CONFIG_DRIVER_LOOP                := y
CONFIG_DRIVER_FS_UFS              := y
CONFIG_DRIVER_FS_FAT              := y
CONFIG_DRIVER_FS_OVERLAYFS        := y
CONFIG_DRIVER_FS_USERFS           := y
CONFIG_KERN_NET                   := y
CONFIG_KERN_NET_IPV4              := y
CONFIG_KERN_NET_IPV6              := y
CONFIG_KERN_NET_ETHERNET          := y
CONFIG_KERN_NET_WIFI              := y
CONFIG_DRIVER_USB_CDC_NCM         := y
CONFIG_DRIVER_USB_CDC_ECM         := y
CONFIG_DRIVER_PCI_RTL8125         := y
CONFIG_DRIVER_PCI_RTL8168         := y
CONFIG_DRIVER_PCI_INTEL_GBE       := y
CONFIG_DRIVER_USB_RTL815X         := y
CONFIG_DRIVER_PCI_INTEL_WIFI     := y
CONFIG_DRIVER_USB_RTL8822BU       := y
CONFIG_DRIVER_GRAPHICS            := y
CONFIG_DRIVER_GRAPHICS_PCAT       := y
CONFIG_DRIVER_GPU                 := y
CONFIG_DRIVER_PCI_I915            := y
CONFIG_DRIVER_PCI_XE              := y
CONFIG_DRIVER_PCI_NVRTX           := y
CONFIG_DRIVER_PCI_AMDRDNA         := y
CONFIG_DRIVER_PCI_VENUS           := y
CONFIG_DRIVER_AUDIO               := y
CONFIG_DRIVER_PCI_HDA             := y
CONFIG_DRIVER_PCI_ACE             := y
CONFIG_DRIVER_HID                 := y
CONFIG_DRIVER_I2C_HID             := y
CONFIG_DRIVER_USB                 := y
CONFIG_DRIVER_PCI_OHCI            := y
CONFIG_DRIVER_PCI_UHCI            := y
CONFIG_DRIVER_PCI_EHCI            := y
CONFIG_DRIVER_PCI_XHCI            := y
CONFIG_DRIVER_TYPEC               := y
CONFIG_DRIVER_USB_HUB             := y
CONFIG_DRIVER_USB_HID             := y
CONFIG_DRIVER_USB_STORAGE         := y
CONFIG_DRIVER_USB_UASP            := y
CONFIG_DRIVER_USB_CCID            := y
CONFIG_DRIVER_USB_BT              := y
CONFIG_DRIVER_USB_UVC             := y
CONFIG_DRIVER_USB_AUDIO           := y
CONFIG_DRIVER_USB_SERIAL          := y
CONFIG_DRIVER_USB_PL2303          := y
CONFIG_DRIVER_USB_FTDI            := y
CONFIG_DRIVER_BT                  := y
CONFIG_DRIVER_INPUT_BRIDGE        := y
CONFIG_KERN_THERMAL               := y
CONFIG_DRIVER_X86_POWER_CONTROL   := y
CONFIG_DRIVER_DELL_SMM_BOOST      := n
CONFIG_DRIVER_CAMERA              := y
CONFIG_DRIVER_ACPI                := y
CONFIG_DRIVER_ACPI_SDHCI          := y
CONFIG_DRIVER_TPM                 := y
CONFIG_DRIVER_I2C                 := y
CONFIG_DRIVER_GPIO                := y
CONFIG_DRIVER_PCI_LPSS_I2C        := y
CONFIG_DRIVER_PCI_LPSS_GPIO       := y
CONFIG_DRIVER_PCI_AMD_GPIO        := y

# The development headers and libraries (/usr/include, libc.a, crt0.o) for the base cc.
CONFIG_ROOTFS_DEVELOPMENT         := y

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
	bootconfirm \
	bootlog \
	bt \
	cal \
	cat \
	cc \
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
	displayctl \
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
	fidoctl \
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
	libzstd \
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
	noct \
	readelf \
	ranlib \
	objdump \
	nohup \
	nologin \
	nslookup \
	ntpdate \
	objcopy \
	od \
	passkey-fido2 \
	passkey-tpm \
	passkey \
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
	wifi \
	write \
	xargs \
	zcat \
	accountd \
	browser \
	calculator \
	calendar \
	calendarsync \
	cloudsync \
	dispsink \
	files \
	imageview \
	ime \
	dict \
	skk-dict \
	klsudo \
	installer \
	sysinst \
	libGL \
	libbrotli \
	libbrowser \
	libcrypto \
	libssl \
	libegl \
	libgif \
	libglesv2 \
	libjpeg \
	libkeiland \
	libmedia \
	libpdf \
	libpng \
	libtruetype \
	libvulkan \
	libwayland-egl \
	libwayland \
	libwoff \
	mailer \
	mailsync \
	mediastorage \
	monitor \
	music \
	notes \
	pdfhelper \
	pdfviewer \
	phone \
	photos \
	preview \
	printd \
	rdp \
	recorder \
	remotefiles \
	remotefilesd \
	sessiond \
	settings \
	terminal \
	textedit \
	videoplayer \
	wayland \
	rdpd \
	wallpapers\
	xserver \
	hand-hershey \
	noto-color-emoji \
	ca-certificates \
	mview \
	zgears

# Taken from the package repository into the root's tree (mk/image-packages.mk).
CONFIG_IMAGE_PACKAGES             +=
