# The compositor backend's security keys (kl_backend_security_key_*): the
# engine's own files, and the files of libpasskey it speaks CTAP2 and U2F
# with.  A build that links it also adds the rules of the relying party
# (userland/desktop/website: webauthn-rules.c, psl.c, psl-table.c), the files
# of libpasskey for its system's raw nodes (os-zedbsd.c and transport-nfc.c,
# or os-linux.c or os-freebsd.c with os-no-card.c) and, without a shared
# libcrypto, libcrypto's sources for crypto-openssl.c.
KL_BACKEND_SECURITY_KEY_SOURCES := userland/desktop/wayland/backend/security-key/security-key.c \
	userland/desktop/wayland/backend/security-key/security-key-command.c \
	userland/desktop/wayland/backend/security-key/security-key-keys.c \
	userland/desktop/wayland/backend/security-key/security-key-result.c \
	userland/desktop/wayland/backend/security-key/security-key-run.c \
	userland/base/libpasskey/cbor.c \
	userland/base/libpasskey/crypto-openssl.c \
	userland/base/libpasskey/ctap2.c \
	userland/base/libpasskey/descriptor.c \
	userland/base/libpasskey/hid.c \
	userland/base/libpasskey/os-posix.c \
	userland/base/libpasskey/pin.c \
	userland/base/libpasskey/u2f.c \
	userland/base/libpasskey/verify.c
