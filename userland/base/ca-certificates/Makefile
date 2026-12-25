# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# ca-certificates (Mozilla's roots)
#
# The trusted roots are one PEM file that curl extracts from Mozilla's
# certdata.txt, keeping only the roots Mozilla trusts to identify TLS
# servers.  The file is used as published; nothing converts it.  The
# certificate data is MPL-2.0, whose text sits beside this Makefile.
#
# It is installed as /etc/ssl/cert.pem, which is the default CA file
# of the libssl library, so a program that asks libssl
# for its default paths finds it without being told.
#
# To update: take the newest dated cacert-YYYY-MM-DD.pem from
# https://curl.se/docs/caextract.html, record its size and the SHA-256
# curl publishes beside it, and check that every certificate still
# parses.
#

CA_CERTIFICATES_MAKEFILE := $(lastword $(MAKEFILE_LIST))
CA_CERTIFICATES_DIR      := $(patsubst %/,%,$(dir $(CA_CERTIFICATES_MAKEFILE)))

include $(CA_CERTIFICATES_DIR)/../package.mk

# "Certificate data from Mozilla as of: Thu Nov  5 04:12:01 2026 GMT", 118 roots.
CA_CERTIFICATES_VERSION := 2026-11-05
CA_CERTIFICATES_ARCHIVE := cacert-2026-11-05.pem
CA_CERTIFICATES_URL := https://curl.se/ca/cacert-2026-11-05.pem
CA_CERTIFICATES_SIZE := 200116
CA_CERTIFICATES_SHA256 := 427c064216761a1e72a8b30f0d954d08cb6e4435a82091fb865afd20c8497285

# The file is fetched once for every build directory and architecture, into
# the repository's build/distfiles, and becomes visible under its real name
# only after its size and SHA-256 are the recorded ones.
CA_CERTIFICATES_DISTDIR := $(abspath $(REPO_ROOT)/build/distfiles)
CA_CERTIFICATES_DISTFILE := $(CA_CERTIFICATES_DISTDIR)/$(CA_CERTIFICATES_ARCHIVE)
CA_CERTIFICATES_VERIFIED := $(CA_CERTIFICATES_DISTDIR)/.verified-$(CA_CERTIFICATES_ARCHIVE)

# The command that fetches it, which is given -o FILE URL and must fail when
# the server answers with an error: curl, or zedBSD's own fetch on a system
# without curl.  fetch checks the server against /etc/ssl/cert.pem, which
# this package puts there, so the system that builds must have it installed.
CA_CERTIFICATES_FETCH ?= $(if $(shell command -v curl 2>/dev/null),\
	curl --fail --location --silent --show-error \
		--retry 3 --retry-all-errors --retry-delay 5,\
	fetch -q)

# $(1) = the file to check against the recorded size and SHA-256.
define CA_CERTIFICATES_VERIFY
	@set -eu; file='$(1)'; \
	test -f "$$file" && test ! -L "$$file" || \
		{ echo "ca-certificates: missing or unsafe file: $$file" >&2; exit 1; }; \
	size=$$(wc -c < "$$file" | tr -d '[:space:]'); \
	test "$$size" = '$(CA_CERTIFICATES_SIZE)' || \
		{ echo "ca-certificates: size mismatch: expected $(CA_CERTIFICATES_SIZE), got $$size: $$file" >&2; exit 1; }; \
	hash=$$(sha256sum "$$file" | awk '{print $$1}'); \
	test "$$hash" = '$(CA_CERTIFICATES_SHA256)' || \
		{ echo "ca-certificates: SHA-256 mismatch: expected $(CA_CERTIFICATES_SHA256), got $$hash: $$file" >&2; exit 1; }
endef

# The download goes to a temporary name and is checked before it is moved
# into place, so a partial or wrong file never has the real name.
$(CA_CERTIFICATES_DISTFILE):
	@mkdir -p '$(CA_CERTIFICATES_DISTDIR)'
	$(CA_CERTIFICATES_FETCH) -o '$@.tmp' '$(CA_CERTIFICATES_URL)'
	$(call CA_CERTIFICATES_VERIFY,$@.tmp)
	@mv '$@.tmp' '$@'

$(CA_CERTIFICATES_VERIFIED): $(CA_CERTIFICATES_DISTFILE)
	$(call CA_CERTIFICATES_VERIFY,$<)
	@touch '$@'

.PHONY: ca-certificates-download
ca-certificates-download: $(CA_CERTIFICATES_VERIFIED)
	@:

ZEDBSD_USERLAND_DOWNLOAD_TARGETS += ca-certificates-download

# A make of this package alone has the download goal's prerequisites fixed
# when package.mk is read, so it names this one itself.
ifndef TOPLEVEL_BUILD
download: ca-certificates-download
endif

CA_CERTIFICATES_LICENSE := $(abspath $(CA_CERTIFICATES_DIR)/MPL-2.0.txt)

.PHONY: ca-certificates
ca-certificates: $(CA_CERTIFICATES_VERIFIED)
	@:

build: ca-certificates

$(eval \
	$(call \
		USERLAND_PACKAGE, \
		ca-certificates, \
		Trusted CA certificates, \
		*, \
		n, \
		package, \
		, \
		y, \
		packages/security, \
		ca-certificates, \
		, \
		0644, \
		custom, \
		/etc/ssl/cert.pem=$(CA_CERTIFICATES_DISTFILE) \
		/usr/share/licenses/ca-certificates/MPL-2.0.txt=$(CA_CERTIFICATES_LICENSE) \
		/usr/share/licenses/ca-certificates/+LICENSE=userland/base/licenses/ca-certificates/+LICENSE \
	)\
)

# The copy into the image waits for the check of the download, not for
# the bare download.
$(STANDALONE_BUILD_DIR)/etc/ssl/cert.pem: $(CA_CERTIFICATES_VERIFIED)
