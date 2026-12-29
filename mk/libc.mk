# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# libc Base
#

LIBC_SOURCES := \
	src/libc/heap.c \
	src/libc/string.c \
	src/libc/ctype.c \
	src/libc/locale.c \
	src/libc/wide.c \
	src/libc/int64.c \
	src/libc/strto.c \
	src/libc/softfloat.c \
	src/libc/fpformat.c \
	src/libc/float-parse.c \
	src/libc/format.c \
	src/libc/stdio.c \
	src/libc/string-extra.c \
	src/libc/fenv.c \
	src/libc/wide-extra.c \
	src/libc/inttypes.c \
	src/libc/stdlib-extra.c \
	src/libc/sort.c \
	src/libc/time-extra.c \
	src/libc/strptime.c \
	src/libc/getdate.c \
	src/libc/stdio-extra.c \
	src/libc/memstream.c \
	src/libc/scan.c \
	src/libc/setjmp.c \
	src/libc/setjmp-compat.c \
	src/libc/err.c \
	src/libc/libgen.c \
	src/libc/search.c \
	src/libc/iconv.c \
	src/libc/random48.c \
	src/libc/random.c \
	src/libc/des.c \
	src/libc/xsi-crypto.c \
	src/libc/ftw.c \
	src/libc/wordexp.c \
	src/libc/ndbm.c \
	src/libc/realpath.c \
	src/libc/tempnam.c \
	src/libc/fallocate.c \
	src/libc/xsi-process.c \
	src/libc/fmtmsg.c \
	src/libc/syslog.c \
	src/libc/syslog-expand.c \
	src/libc/sysv-ipc.c \
	src/libc/sysv-ipc-convert.c \
	src/libc/catalog.c \
	src/libc/locale-db.c \
	src/libc/strfmon.c \
	src/libc/fnmatch.c \
	src/libc/openbsd.c \
	src/libc/openbsd-vis.c \
	src/libc/openbsd-base64.c \
	src/libc/readpassphrase.c \
	src/libc/getpass.c \
	src/libc/openbsd-opts.c \
	src/libc/openbsd-glob.c \
	src/libc/openbsd-digest.c \
	src/libc/openbsd-sha2.c \
	src/libc/posix.c \
	src/libc/timezone-data.c \
	src/libc/aio.c \
	src/libc/environment.c \
	src/libc/sysconf.c \
	src/libc/dlfcn.c \
	src/libc/static-tls.c \
	src/libc/poll.c \
	src/libc/termios.c \
	src/libc/pthread.c \
	src/libc/pthread-robust.c \
	src/libc/pthread-robust-logic.c \
	src/libc/pthread-pshared.c \
	src/libc/timer.c \
	src/libc/sigev-thread.c \
	src/libc/shm.c \
	src/libc/semaphore.c \
	src/libc/mqueue.c \
	src/libc/mqueue-token.c \
	src/libc/socket.c \
	src/libc/resolver.c \
	src/libc/resolver-dns.c \
	src/libc/signal.c \
	src/libc/account.c \
	src/libc/crypt.c \
	src/libc/utmpx.c \
	src/libc/getlogin.c \
	src/libc/atomic-runtime.c \
	src/libc/resolv.c \
	src/libc/regex/rx-base.c \
	src/libc/regex/rx-set.c \
	src/libc/regex/rx-tree.c \
	src/libc/regex/rx-parse.c \
	src/libc/regex/rx-prog.c \
	src/libc/regex/rx-text.c \
	src/libc/regex/rx-nfa.c \
	src/libc/regex/rx-scan.c \
	src/libc/regex/rx-resolve.c \
	src/libc/regex/rx-walk.c \
	src/libc/regex/rx-memo.c \
	src/libc/regex/rx-search.c \
	src/libc/regex/rx-chain.c \
	src/libc/regex/rx-api.c \
	src/libc/regex/rx-error.c \
	src/libc/locale-ctype.c \
	src/libc/locale-collate.c

# The libraries whose functions the C library carries, each an empty archive
# the platform's libc.mk makes beside libc.a.
LIBC_EMPTY_ARCHIVE_NAMES := \
	libm.a \
	libpthread.a \
	libdl.a \
	librt.a \
	libxnet.a

CRT0_ASM := \
	src/libc/crt/crt0-$(ZEDBSD_ARCHITECTURE).S

CRT1_ASM := \
	src/libc/crt/crt1-$(ZEDBSD_ARCHITECTURE).S

LIBM_SOURCES := \
	src/libc/math/support.c \
	src/libc/math/classify.c \
	src/libc/math/rounding.c \
	src/libc/math/remainder.c \
	src/libc/math/fma.c \
	src/libc/math/sqrt.c \
	src/libc/math/float.c \
	src/libc/math/long-double.c \
	src/libc/math/long-double-support.c \
	src/libc/math/long-double-classify.c \
	src/libc/math/long-double-round.c \
	src/libc/math/long-double-remainder.c \
	src/libc/math/long-double-arith.c \
	src/libc/math/tables.c \
	src/libc/math/exp.c \
	src/libc/math/log.c \
	src/libc/math/pow.c \
	src/libc/math/trig.c \
	src/libc/math/atrig.c \
	src/libc/math/hyperbolic.c \
	src/libc/math/cbrt-hypot.c \
	src/libc/math/complex.c \
	src/libc/math/complex-float.c \
	src/libc/math/complex-long-double.c \
	src/libc/math/complex-hyperbolic.c \
	src/libc/math/complex-inverse.c \
	src/libc/math/erf.c \
	src/libc/math/gamma.c \
	src/libc/math/bessel.c

LIBM_HEADERS := \
	src/libc/math/math-internal.h \
	src/libc/math/math-constants.h \
	src/libc/math/long-double-core.h

LIBM_FP_CFLAGS := -frounding-math
