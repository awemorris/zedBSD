POSIX.1-2024 system interfaces: the C library
=============================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

System interfaces that the C library implements without a dedicated system call: strings, stdio, mathematics, locale, wide characters, regular expressions, time conversion, name resolution and the like.
Source tree compared: the zedBSD tree at commit `a8a987eb1a`. Spec: XSH, the function index of Issue 8.

## How the rows were produced

Each function of the standard's index is looked up in the header it names (the header is preprocessed with GCC under `_XOPEN_SOURCE=800`, `-nostdinc`, `-I include/libc -I include`) and in the symbols of the C library, which was compiled from `src/libc` for x86_64 and read with `llvm-nm`. The libc source that defines the function and the kernel calls (`KERN_SYS_*`) its body uses are recorded. A function is placed in this document by what implements it: a function whose body calls the kernel directly is in [syscalls](syscalls.md), one that the standard groups with threads or realtime facilities is in [threads-realtime](threads-realtime.md), and the rest is in [libc](libc.md). A function that is not defined anywhere is placed by its header.

Depth is `P` (presence) unless a row says `R`: a row marked `R` was read against the reference page, and the gap is stated. The rows of the `XSI` option and of the option groups were judged in the later stages: a row with no read or measured result is depth `P` and its Evidence is the mechanical result; an `n/a` row belongs to an option that zedBSD reports as unsupported (see [options](options.md)).

| Function | Hdr | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `CMPLX` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `CMPLXF` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `CMPLXL` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `a64l` | stdlib.h | XSI | partial | H | src/libc/random.c: converts up to six characters into 36 bits; the standard limits the value to 32 bits (`a64l("zzzzzz")` returns 68719476735, 4294967295 expected); run against a reference implementation |
| `abs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `acos` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:323`) |
| `acosf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:438`) |
| `acosh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:271`) |
| `acoshf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:446`) |
| `acoshl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:891`) |
| `acosl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:778`) |
| `aligned_alloc` | stdlib.h | Base | supported | P | declared, defined in libc |
| `alphasort` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6037`) |
| `asctime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7820`) |
| `asctime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7782`) |
| `asin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:266`) |
| `asinf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:418`) |
| `asinh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:221`) |
| `asinhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:426`) |
| `asinhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:875`) |
| `asinl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:762`) |
| `asprintf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `assert` | assert.h | Base | supported | P | defined as a macro in the header |
| `at_quick_exit` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:93`) |
| `atan2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:146`) |
| `atan2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:397`) |
| `atan2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:810`) |
| `atanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:377`) |
| `atanh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:315`) |
| `atanhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:462`) |
| `atanhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:907`) |
| `atanl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:794`) |
| `atexit` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/stdlib-extra.c:68`) |
| `atof` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atoi` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atol` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atoll` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atomic_compare_exchange_strong` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_compare_exchange_strong_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_compare_exchange_weak` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_compare_exchange_weak_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_exchange` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_exchange_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_add` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_add_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_and` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_and_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_or` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_or_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_sub` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_sub_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_xor` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_fetch_xor_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_flag_clear` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_flag_clear_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_flag_test_and_set` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_flag_test_and_set_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_init` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_is_lock_free` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_load` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_load_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_signal_fence` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_store` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_store_explicit` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `atomic_thread_fence` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `basename` | libgen.h | XSI | supported | H | src/libc/libgen.c: 18 path forms (empty, `/`, `//`, trailing slashes, `.`, `..`, NULL) gave the reference result; `dirname("//")` returns `/`, which is allowed |
| `be16toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:474`) |
| `be32toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:479`) |
| `be64toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:484`) |
| `bind_textdomain_codeset` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:519`) |
| `bindtextdomain` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:476`) |
| `bsearch` | stdlib.h | Base | supported | P | declared, defined in libc |
| `btowc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1197`) |
| `c16rtomb` | uchar.h | Base | supported | P | declared, defined in libc |
| `c32rtomb` | uchar.h | Base | supported | P | declared, defined in libc |
| `cabs` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cabsf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cabsl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacos` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacosf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacosh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacoshf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacoshl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cacosl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `calloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1272`) |
| `carg` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cargf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cargl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casin` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casinf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casinh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casinhf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casinhl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `casinl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catan` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catanf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catanh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catanhf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catanhl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catanl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `catclose` | nl_types.h | Base | supported | P | declared, defined in libc (`src/libc/catalog.c:322`) |
| `catgets` | nl_types.h | Base | supported | P | declared, defined in libc (`src/libc/catalog.c:283`) |
| `catopen` | nl_types.h | Base | supported | P | declared, defined in libc (`src/libc/catalog.c:225`) |
| `cbrt` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:47`) |
| `cbrtf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:187`) |
| `cbrtl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:923`) |
| `ccos` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ccosf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ccosh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ccoshf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ccoshl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ccosl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ceil` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:86`) |
| `ceilf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:53`) |
| `ceill` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:371`) |
| `cexp` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cexpf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cexpl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cfgetispeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:213`) |
| `cfgetospeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:224`) |
| `cfsetispeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:235`) |
| `cfsetospeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:256`) |
| `cimag` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cimagf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cimagl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `clearerr` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:264`) |
| `clock` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:8286`); kernel call `times` |
| `clog` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `clogf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `clogl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `closedir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6179`) |
| `closelog` | syslog.h | XSI | supported | R | src/libc/syslog.c |
| `confstr` | unistd.h | Base | partial | R | src/libc/posix.c `confstr_value`: 17 of the 39 `_CS_*` names; the `_CS_POSIX_V7_*` names (obsolescent) and `_CS_V7_ENV` are missing |
| `conj` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `conjf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `conjl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `copysign` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:138`) |
| `copysignf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:157`) |
| `copysignl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:96`) |
| `cos` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:81`) |
| `cosf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:129`) |
| `cosh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:123`) |
| `coshf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:386`) |
| `coshl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:843`) |
| `cosl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:730`) |
| `cpow` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cpowf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cpowl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cproj` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cprojf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `cprojl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `creal` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `crealf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `creall` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `crypt` | unistd.h | XSI | partial | R | src/libc/crypt.c: only a `$6$` (SHA-512) setting is accepted; the two-character salt that the standard describes fails with `EINVAL`; the first two bytes of the result are `$6`, not the salt |
| `csin` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csinf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csinh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csinhf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csinhl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csinl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csqrt` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csqrtf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `csqrtl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctan` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctanf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctanh` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctanhf` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctanhl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctanl` | complex.h | Base | missing | P | missing: header `<complex.h>` does not exist |
| `ctermid` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:353`) |
| `ctime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7856`) |
| `ctime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7837`) |
| `daylight` | time.h | XSI | supported | R | set by `tzset()` |
| `dbm_clearerr` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_close` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_delete` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_error` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_fetch` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_firstkey` | ndbm.h | XSI | supported | R | src/libc/ndbm.c: iterates in insertion order |
| `dbm_nextkey` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_open` | ndbm.h | XSI | partial | R | src/libc/ndbm.c: the `mode` argument is ignored (files get the default mode); the database is kept whole in memory; the file format is private (`ZDBM`) and not compatible with other implementations; no locking |
| `dbm_store` | ndbm.h | XSI | partial | R | src/libc/ndbm.c: every store rewrites the whole `.pag` file (O(n) per call); no locking between processes |
| `dcgettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:873`) |
| `dcgettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:866`) |
| `dcngettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:911`) |
| `dcngettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:903`) |
| `dgettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:879`) |
| `dgettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:885`) |
| `difftime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7770`) |
| `dirfd` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6249`) |
| `dirname` | libgen.h | XSI | supported | H | src/libc/libgen.c: same test as `basename()`; `dirname("//")` returns `/`, which is allowed |
| `div` | stdlib.h | Base | supported | P | declared, defined in libc |
| `dladdr` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:190`) |
| `dlclose` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:226`) |
| `dlerror` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:261`) |
| `dlopen` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:38`) |
| `dlsym` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:113`) |
| `dngettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:919`) |
| `dngettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:926`) |
| `dprintf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `drand48` | stdlib.h | XSI | supported | H | src/libc/random48.c: identical to a reference LCG over `srand48`, `seed48`, `lcong48` sequences (16 values) |
| `duplocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:394`) |
| `encrypt` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/xsi-crypto.c:86`) |
| `endgrent` | grp.h | XSI | supported | R | src/libc/account.c |
| `endhostent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2074`) |
| `endnetent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2599`) |
| `endprotoent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2444`) |
| `endpwent` | pwd.h | XSI | supported | R | src/libc/account.c |
| `endservent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1692`) |
| `endutxent` | utmpx.h | XSI | supported | R | src/libc/utmpx.c |
| `environ` | unistd.h | Base | supported | P | declared, defined in libc |
| `erand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `erf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/erf.c:50`) |
| `erfc` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/erf.c:100`) |
| `erfcf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/erf.c:172`) |
| `erfcl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:972`) |
| `erff` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/erf.c:152`) |
| `erfl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:956`) |
| `errno` | errno.h | Base | supported | P | defined as a macro in the header |
| `execl` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4378`) |
| `execle` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4397`) |
| `execlp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4416`) |
| `execv` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4325`) |
| `execvp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4342`) |
| `exit` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:8414`) |
| `exp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:155`) |
| `exp2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:205`) |
| `exp2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:362`) |
| `exp2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:601`) |
| `expf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:342`) |
| `expl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:585`) |
| `expm1` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:269`) |
| `expm1f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:382`) |
| `expm1l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:617`) |
| `fabs` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:116`) |
| `fabsf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:127`) |
| `fabsl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:78`) |
| `fclose` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6529`) |
| `fdim` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:462`) |
| `fdimf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:489`) |
| `fdiml` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:222`) |
| `fdopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6377`) |
| `fdopendir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5930`) |
| `feclearexcept` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:26`) |
| `fegetenv` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:35`) |
| `fegetexceptflag` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:44`) |
| `fegetround` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:53`) |
| `feholdexcept` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:59`) |
| `feof` | stdio.h | Base | supported | P | declared, defined in libc |
| `feraiseexcept` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:67`) |
| `ferror` | stdio.h | Base | supported | P | declared, defined in libc |
| `fesetenv` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:76`) |
| `fesetexceptflag` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:90`) |
| `fesetround` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:103`) |
| `fetestexcept` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:112`) |
| `feupdateenv` | fenv.h | Base | supported | P | declared, defined in libc (`src/libc/fenv.c:121`) |
| `fflush` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6573`) |
| `ffs` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `ffsl` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `ffsll` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `fgetc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:227`) |
| `fgetpos` | stdio.h | Base | supported | P | declared, defined in libc |
| `fgets` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6851`) |
| `fgetwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:366`) |
| `fgetws` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `fileno` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5784`) |
| `flockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:31`) |
| `floor` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:68`) |
| `floorf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:37`) |
| `floorl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:355`) |
| `fma` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/fma.c:44`) |
| `fmaf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/fma.c:155`) |
| `fmal` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:551`) |
| `fmax` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:394`) |
| `fmaxf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:428`) |
| `fmaxl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:205`) |
| `fmemopen` | stdio.h | Base | missing | P | not declared and not defined |
| `fmin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:326`) |
| `fminf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:360`) |
| `fminl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:188`) |
| `fmod` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:55`) |
| `fmodf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:182`) |
| `fmodl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:499`) |
| `fmtmsg` | fmtmsg.h | XSI | partial | R | src/libc/fmtmsg.c: when both `MM_PRINT` and `MM_CONSOLE` fail it returns `MM_NOMSG|MM_NOCON` and never `MM_NOTOK`; `MSGVERB` is matched with `strstr` (a keyword inside another word counts); the severity is only the four standard names |
| `fnmatch` | fnmatch.h | Base | supported | P | declared, defined in libc (`src/libc/fnmatch.c:184`) |
| `fopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6303`) |
| `fpathconf` | unistd.h | Base | partial | R | same table as `pathconf()`: 10 of the 23 `_PC_*` names |
| `fpclassify` | math.h | Base | supported | P | defined as a macro in the header |
| `fprintf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `fputc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:219`) |
| `fputs` | stdio.h | Base | supported | P | declared, defined in libc |
| `fputwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:350`) |
| `fputws` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `fread` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6613`) |
| `free` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1292`) |
| `freeaddrinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:301`) |
| `freelocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:421`) |
| `freopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7461`) |
| `frexp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:614`) |
| `frexpf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:645`) |
| `frexpl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:271`) |
| `fscanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:261`) |
| `fseek` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6892`) |
| `fseeko` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6999`) |
| `fsetpos` | stdio.h | Base | supported | P | declared, defined in libc |
| `ftell` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6963`) |
| `ftello` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7025`) |
| `ftok` | sys/ipc.h | XSI | supported | R | src/libc/xsi-process.c: combines the project byte, the device and the inode |
| `ftrylockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:63`) |
| `funlockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:86`) |
| `fwide` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:336`) |
| `fwprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `fwrite` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6723`) |
| `fwscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `gai_strerror` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:320`) |
| `getaddrinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:225`) |
| `getc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6801`) |
| `getc_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:238`) |
| `getchar` | stdio.h | Base | supported | P | declared, defined in libc |
| `getchar_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:244`) |
| `getdate` | time.h | XSI | partial | R | src/libc/time-extra.c: `getdate_err` 3 (template file not a regular file) and 8 (invalid input) are never set; fields the template does not give are taken from the current time without the standard's rules for a day name or a time only |
| `getdate_err` | time.h | XSI | partial | R | src/libc/time-extra.c: the values 3 and 8 are never set (see `getdate()`) |
| `getdelim` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd.c:577`) |
| `getenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:382`) |
| `getgrent` | grp.h | XSI | supported | R | src/libc/account.c |
| `getgrgid` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:282`) |
| `getgrgid_r` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:237`) |
| `getgrnam` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:261`) |
| `getgrnam_r` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:213`) |
| `gethostent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2091`) |
| `gethostid` | unistd.h | XSI | supported | R | src/libc/xsi-process.c: reads `/etc/hostid`, otherwise a hash of the host name |
| `gethostname` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5207`) |
| `getline` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd.c:648`) |
| `getlocalename_l` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:334`) |
| `getlogin` | unistd.h | Base | partial | R | src/libc/posix.c returns the constant string `root` and does not consult the controlling terminal or `utmpx` |
| `getlogin_r` | unistd.h | Base | partial | R | src/libc/posix.c copies the constant string `root` |
| `getnameinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:370`) |
| `getnetbyaddr` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2632`) |
| `getnetbyname` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2618`) |
| `getnetent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2608`) |
| `getopt` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:271`) |
| `getprotobyname` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2463`) |
| `getprotobynumber` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2477`) |
| `getprotoent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2453`) |
| `getpwent` | pwd.h | XSI | supported | R | src/libc/account.c: skips comments and malformed lines |
| `getpwnam` | pwd.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:105`) |
| `getpwnam_r` | pwd.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:57`) |
| `getpwuid` | pwd.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:126`) |
| `getpwuid_r` | pwd.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:81`) |
| `getservbyname` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1786`) |
| `getservbyport` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1800`) |
| `getservent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1710`) |
| `getsubopt` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/stdlib-extra.c:508`) |
| `gettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:891`) |
| `gettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:897`) |
| `getutxent` | utmpx.h | XSI | supported | R | src/libc/utmpx.c |
| `getutxid` | utmpx.h | XSI | partial | R | src/libc/utmpx.c: compares only `ut_id` (and the type for `BOOT_TIME`); the standard also matches `OLD_TIME` and `NEW_TIME` by type |
| `getutxline` | utmpx.h | XSI | supported | R | src/libc/utmpx.c: matches `LOGIN_PROCESS` and `USER_PROCESS` by line |
| `getwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `getwchar` | wchar.h | Base | supported | P | declared, defined in libc |
| `glob` | glob.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd-glob.c:635`) |
| `globfree` | glob.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd-glob.c:722`) |
| `gmtime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7565`) |
| `gmtime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7517`) |
| `hcreate` | search.h | XSI | supported | H | src/libc/search.c: enter, find, re-enter (keeps the first datum) and destroy gave the reference result |
| `hdestroy` | search.h | XSI | supported | H | same test as `hcreate()` |
| `hsearch` | search.h | XSI | supported | H | same test as `hcreate()` |
| `htobe16` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:444`) |
| `htobe32` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:449`) |
| `htobe64` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:454`) |
| `htole16` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:459`) |
| `htole32` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:464`) |
| `htole64` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:469`) |
| `htonl` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:735`) |
| `htons` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:701`) |
| `hypot` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:118`) |
| `hypotf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:203`) |
| `hypotl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:939`) |
| `iconv` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:280`) |
| `iconv_close` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:387`) |
| `iconv_open` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:243`) |
| `if_freenameindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1194`) |
| `if_indextoname` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1082`) |
| `if_nameindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1117`) |
| `if_nametoindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1047`) |
| `ilogb` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:518`) |
| `ilogbf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:554`) |
| `ilogbl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:239`) |
| `imaxabs` | inttypes.h | Base | supported | P | declared, defined in libc |
| `imaxdiv` | inttypes.h | Base | supported | P | declared, defined in libc |
| `in6addr_any` | netinet/in.h | IP6 | supported | P | declared, defined in libc |
| `in6addr_loopback` | netinet/in.h | IP6 | supported | P | declared, defined in libc |
| `inet_addr` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:819`) |
| `inet_ntoa` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:942`) |
| `inet_ntop` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:868`) |
| `inet_pton` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:836`) |
| `initstate` | stdlib.h | XSI | supported | H | src/libc/random.c: a state of 256 bytes gives the reference sequence; a state smaller than 8 bytes fails with `EINVAL` |
| `insque` | search.h | XSI | supported | H | src/libc/search.c: queue insert and remove gave the reference result |
| `isalnum` | ctype.h | Base | supported | P | declared, defined in libc |
| `isalnum_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1827`) |
| `isalpha` | ctype.h | Base | supported | P | declared, defined in libc |
| `isalpha_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1845`) |
| `isatty` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5134`) |
| `isblank` | ctype.h | Base | supported | P | declared, defined in libc |
| `isblank_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1863`) |
| `iscntrl` | ctype.h | Base | supported | P | declared, defined in libc |
| `iscntrl_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1881`) |
| `isdigit` | ctype.h | Base | supported | P | declared, defined in libc |
| `isdigit_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1899`) |
| `isfinite` | math.h | Base | supported | P | defined as a macro in the header |
| `isgraph` | ctype.h | Base | supported | P | declared, defined in libc |
| `isgraph_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1917`) |
| `isgreater` | math.h | Base | supported | P | defined as a macro in the header |
| `isgreaterequal` | math.h | Base | supported | P | defined as a macro in the header |
| `isinf` | math.h | Base | supported | P | defined as a macro in the header |
| `isless` | math.h | Base | supported | P | defined as a macro in the header |
| `islessequal` | math.h | Base | supported | P | defined as a macro in the header |
| `islessgreater` | math.h | Base | supported | P | defined as a macro in the header |
| `islower` | ctype.h | Base | supported | P | declared, defined in libc |
| `islower_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1935`) |
| `isnan` | math.h | Base | supported | P | defined as a macro in the header |
| `isnormal` | math.h | Base | supported | P | defined as a macro in the header |
| `isprint` | ctype.h | Base | supported | P | declared, defined in libc |
| `isprint_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1953`) |
| `ispunct` | ctype.h | Base | supported | P | declared, defined in libc |
| `ispunct_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1971`) |
| `isspace` | ctype.h | Base | supported | P | declared, defined in libc |
| `isspace_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1989`) |
| `isunordered` | math.h | Base | supported | P | defined as a macro in the header |
| `isupper` | ctype.h | Base | supported | P | declared, defined in libc |
| `isupper_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2007`) |
| `iswalnum` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswalnum_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2043`) |
| `iswalpha` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswalpha_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1359`) |
| `iswblank` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswblank_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1368`) |
| `iswcntrl` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswcntrl_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1377`) |
| `iswctype` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:299`) |
| `iswctype_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1458`) |
| `iswdigit` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswdigit_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1386`) |
| `iswgraph` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswgraph_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1395`) |
| `iswlower` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswlower_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1404`) |
| `iswprint` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswprint_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1413`) |
| `iswpunct` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswpunct_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1422`) |
| `iswspace` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswspace_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1431`) |
| `iswupper` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswupper_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1440`) |
| `iswxdigit` | wctype.h | Base | supported | P | declared, defined in libc |
| `iswxdigit_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1449`) |
| `isxdigit` | ctype.h | Base | supported | P | declared, defined in libc |
| `isxdigit_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2025`) |
| `j0` | math.h | XSI | supported | H | src/libc/math/bessel.c: equal to a reference to 9 digits at 13 arguments (0, small, large, negative) |
| `j1` | math.h | XSI | supported | H | same test as `j0()` |
| `jn` | math.h | XSI | supported | H | same test as `j0()` (n = 3) |
| `jrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `kill_dependency` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `l64a` | stdlib.h | XSI | partial | H | src/libc/random.c: encodes 36 bits (`l64a(0x123456789)` returns six characters); the standard uses only the low 32 bits of the argument; run against a reference implementation |
| `labs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `lcong48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `ldexp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:736`) |
| `ldexpf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:753`) |
| `ldexpl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:305`) |
| `ldiv` | stdlib.h | Base | supported | P | declared, defined in libc |
| `le16toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:489`) |
| `le32toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:494`) |
| `le64toh` | endian.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:499`) |
| `lfind` | search.h | XSI | supported | H | src/libc/search.c: gave the reference result |
| `lgamma` | math.h | XSI | supported | H | src/libc/math/gamma.c: equal to a reference to 9 digits at 14 arguments; a pole sets `ERANGE` and returns +Inf |
| `lgammaf` | math.h | XSI | supported | H | same test as `lgamma()` |
| `lgammal` | math.h | XSI | supported | P | src/libc/math/long-double.c: not run |
| `llabs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `lldiv` | stdlib.h | Base | supported | P | declared, defined in libc |
| `llrint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:181`) |
| `llrintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:134`) |
| `llrintl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:451`) |
| `llround` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:229`) |
| `llroundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:166`) |
| `llroundl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:483`) |
| `localeconv` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:969`) |
| `localtime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7711`) |
| `localtime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7661`) |
| `lockf` | unistd.h | XSI | supported | R | src/libc/posix.c: wraps `fcntl` record locks; `F_TEST` reports `EACCES` |
| `log` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:138`) |
| `log10` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:184`) |
| `log10f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:297`) |
| `log10l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:665`) |
| `log1p` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:211`) |
| `log1pf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:313`) |
| `log1pl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:681`) |
| `log2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:158`) |
| `log2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:281`) |
| `log2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:649`) |
| `logb` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:570`) |
| `logbf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:598`) |
| `logbl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:255`) |
| `logf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:265`) |
| `logl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:633`) |
| `longjmp` | setjmp.h | Base | supported | P | declared, defined in libc (`src/libc/setjmp.c:19`) |
| `lrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `lrint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:154`) |
| `lrintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:118`) |
| `lrintl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:435`) |
| `lround` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:205`) |
| `lroundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:150`) |
| `lroundl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:467`) |
| `lsearch` | search.h | XSI | supported | H | src/libc/search.c: gave the reference result |
| `malloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1262`) |
| `mblen` | stdlib.h | Base | supported | P | declared, defined in libc |
| `mbrlen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1154`) |
| `mbrtoc16` | uchar.h | Base | supported | P | declared, defined in libc |
| `mbrtoc32` | uchar.h | Base | supported | P | declared, defined in libc |
| `mbrtowc` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1074`) |
| `mbsinit` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1068`) |
| `mbsnrtowcs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1503`) |
| `mbsrtowcs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1211`) |
| `mbstowcs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `mbtowc` | stdlib.h | Base | supported | P | declared, defined in libc |
| `memccpy` | string.h | XSI | supported | R | src/libc/string-extra.c: stops after the first copy of the byte |
| `memchr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:414`) |
| `memcmp` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:428`) |
| `memcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:241`) |
| `memmem` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:80`) |
| `memmove` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:358`) |
| `memset` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:401`) |
| `mkdtemp` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd.c:139`) |
| `mkostemp` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/tempnam.c:65`) |
| `mkstemp` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/tempnam.c:71`) |
| `mktime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7728`) |
| `modf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:820`) |
| `modff` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:854`) |
| `modfl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:119`) |
| `mrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `nan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:178`) |
| `nanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:191`) |
| `nanl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:138`) |
| `nearbyint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:138`) |
| `nearbyintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:102`) |
| `nearbyintl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:419`) |
| `newlocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:355`) |
| `nextafter` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:204`) |
| `nextafterf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:233`) |
| `nextafterl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:154`) |
| `nexttoward` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:263`) |
| `nexttowardf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:295`) |
| `nexttowardl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:171`) |
| `nftw` | ftw.h | XSI | partial | R | src/libc/ftw.c: `FTW_CHDIR` is accepted but the process never changes directory; the `fd_limit` argument is ignored (allowed); a path of 256 bytes or more fails with `ENAMETOOLONG` because `PATH_MAX` is 256 |
| `ngettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:933`) |
| `ngettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:939`) |
| `nl_langinfo` | langinfo.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1022`) |
| `nl_langinfo_l` | langinfo.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1639`) |
| `nrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `ntohl` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:754`) |
| `ntohs` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:719`) |
| `open_memstream` | stdio.h, wchar.h | Base | missing | P | not declared and not defined |
| `open_wmemstream` | stdio.h, wchar.h | Base | missing | P | not declared and not defined |
| `opendir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5898`) |
| `openlog` | syslog.h | XSI | supported | R | src/libc/syslog.c: sends datagrams to `/run/log`; `LOG_PID`, `LOG_CONS`, `LOG_NDELAY`, `LOG_PERROR` honored; messages dropped when the daemon is behind are counted |
| `optarg` | unistd.h | Base | supported | P | declared, defined in libc |
| `opterr` | unistd.h | Base | supported | P | declared, defined in libc |
| `optind` | unistd.h | Base | supported | P | declared, defined in libc |
| `optopt` | unistd.h | Base | supported | P | declared, defined in libc |
| `pathconf` | unistd.h | Base | partial | R | src/libc/posix.c `path_limit`: 10 of the 23 `_PC_*` names; `FILESIZEBITS`, `SYMLINK_MAX`, `REC_*`, `ALLOC_SIZE_MIN`, `ASYNC_IO`, `SYNC_IO`, `PRIO_IO`, `TIMESTAMP_RESOLUTION` and `2_SYMLINKS` are missing |
| `pclose` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6495`) |
| `perror` | stdio.h | Base | supported | P | declared, defined in libc |
| `popen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6415`) |
| `posix_memalign` | stdlib.h | ADV | supported | R | src/libc/stdlib-extra.c |
| `posix_spawn_file_actions_addchdir` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3817`) |
| `posix_spawn_file_actions_addclose` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3725`) |
| `posix_spawn_file_actions_adddup2` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3751`) |
| `posix_spawn_file_actions_addfchdir` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3849`) |
| `posix_spawn_file_actions_addopen` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3779`) |
| `posix_spawn_file_actions_destroy` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3709`) |
| `posix_spawn_file_actions_init` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3693`) |
| `posix_spawnattr_destroy` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:4002`) |
| `posix_spawnattr_init` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3986`) |
| `pow` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/pow.c:54`) |
| `powf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/pow.c:157`) |
| `powl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:697`) |
| `printf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `psiginfo` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:672`) |
| `psignal` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:657`) |
| `putc` | stdio.h | Base | supported | P | declared, defined in libc |
| `putc_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:250`) |
| `putchar` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:156`) |
| `putchar_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:256`) |
| `putenv` | stdlib.h | XSI | supported | R | src/libc/posix.c: the caller's string becomes the entry; `EINVAL` without `=` |
| `puts` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:162`) |
| `pututxline` | utmpx.h | XSI | partial | R | src/libc/utmpx.c: searches from the start of the file, not backward from the current position; locks the file for the write |
| `putwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `putwchar` | wchar.h | Base | supported | P | declared, defined in libc |
| `qsort` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/sort.c:98`) |
| `qsort_r` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/sort.c:127`) |
| `quick_exit` | stdlib.h | Base | supported | P | declared, defined in libc |
| `rand` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:165`) |
| `random` | stdlib.h | XSI | supported | H | src/libc/random.c: output equals a reference additive-feedback generator for three seeds |
| `readdir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5972`); kernel call `getdents` |
| `readdir_r` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6006`) |
| `realloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1282`) |
| `reallocarray` | stdlib.h | Base | supported | P | declared, defined in libc |
| `realpath` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/realpath.c:20`) |
| `regcomp` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/regcomp.c:2731`) |
| `regerror` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/regerror.c:27`) |
| `regexec` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/regexec.c:979`) |
| `regfree` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/regcomp.c:2938`) |
| `remainder` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:99`) |
| `remainderf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:199`) |
| `remainderl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:516`) |
| `remove` | stdio.h | Base | supported | P | declared, defined in libc |
| `remque` | search.h | XSI | supported | H | same test as `insque()` |
| `remquo` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:118`) |
| `remquof` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:216`) |
| `remquol` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:533`) |
| `rename` | stdio.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2169`); kernel call `rename` |
| `renameat` | stdio.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2187`); kernel call `renameat` |
| `rewind` | stdio.h | Base | supported | P | declared, defined in libc |
| `rewinddir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6202`) |
| `rint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:121`) |
| `rintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:85`) |
| `rintl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:403`) |
| `round` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:104`) |
| `roundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:69`) |
| `roundl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:387`) |
| `scalbln` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:770`) |
| `scalblnf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:795`) |
| `scalblnl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:322`) |
| `scalbn` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:662`) |
| `scalbnf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:699`) |
| `scalbnl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:288`) |
| `scandir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6054`) |
| `scanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:299`) |
| `secure_getenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:412`) |
| `seed48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `seekdir` | dirent.h | XSI | supported | R | src/libc/posix.c: `lseek` on the directory descriptor; `readdir` reads one record per call from the kernel so the offset is exact |
| `setbuf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7383`) |
| `setenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:428`) |
| `setgrent` | grp.h | XSI | supported | R | src/libc/account.c: reads `/etc/group` |
| `sethostent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2061`) |
| `setjmp` | setjmp.h | Base | supported | P | defined as a macro in the header |
| `setkey` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/xsi-crypto.c:68`) |
| `setlocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:294`) |
| `setlogmask` | syslog.h | XSI | supported | R | src/libc/syslog.c |
| `setnetent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2590`) |
| `setprotoent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2435`) |
| `setpwent` | pwd.h | XSI | supported | R | src/libc/account.c: reads `/etc/passwd` |
| `setservent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1674`) |
| `setstate` | stdlib.h | XSI | supported | R | src/libc/random.c: validates the header word of the state; `EINVAL` on a bad one |
| `setutxent` | utmpx.h | XSI | supported | R | src/libc/utmpx.c: the database is `/var/run/utmpx` |
| `setvbuf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7317`) |
| `sig2str` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:555`) |
| `sigaddset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:330`) |
| `sigdelset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:350`) |
| `sigemptyset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:292`) |
| `sigfillset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:311`) |
| `sigismember` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:370`) |
| `siglongjmp` | setjmp.h | Base | supported | P | declared, defined in libc (`src/libc/setjmp.c:31`) |
| `signal` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:269`) |
| `signbit` | math.h | Base | supported | P | defined as a macro in the header |
| `signgam` | math.h | XSI | supported | H | src/libc/math/gamma.c: set by `lgamma()` (-1 for a negative gamma) |
| `sigsetjmp` | setjmp.h | Base | supported | P | defined as a macro in the header |
| `sin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:65`) |
| `sinf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:113`) |
| `sinh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:56`) |
| `sinhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:366`) |
| `sinhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:827`) |
| `sinl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:714`) |
| `sleep` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3491`) |
| `snprintf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `sprintf` | stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `sqrt` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/sqrt.c:71`) |
| `sqrtf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/sqrt.c:109`) |
| `sqrtl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:569`) |
| `srand` | stdlib.h | Base | supported | P | declared, defined in libc |
| `srand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `srandom` | stdlib.h | XSI | supported | H | src/libc/random.c: same test as `random()` |
| `sscanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:202`) |
| `stderr` | stdio.h | Base | supported | P | declared, defined in libc |
| `stdin` | stdio.h | Base | supported | P | declared, defined in libc |
| `stdout` | stdio.h | Base | supported | P | declared, defined in libc |
| `stpcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:613`) |
| `stpncpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:635`) |
| `str2sig` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:593`) |
| `strcasecmp` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:119`) |
| `strcasecmp_l` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:145`) |
| `strcat` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:506`) |
| `strchr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:523`) |
| `strcmp` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:461`) |
| `strcoll` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1036`) |
| `strcoll_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1303`) |
| `strcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:484`) |
| `strcspn` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:43`) |
| `strdup` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:562`) |
| `strerror` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:573`) |
| `strerror_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:655`) |
| `strerror_r` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:598`) |
| `strfmon` | monetary.h | Base | missing | P | missing: header `<monetary.h>` does not exist |
| `strfmon_l` | monetary.h | Base | missing | P | missing: header `<monetary.h>` does not exist |
| `strftime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:8266`) |
| `strftime_l` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7873`) |
| `strlcat` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:225`) |
| `strlcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:214`) |
| `strlen` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:443`) |
| `strncasecmp` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:128`) |
| `strncasecmp_l` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:167`) |
| `strncat` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:513`) |
| `strncmp` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:471`) |
| `strncpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:493`) |
| `strndup` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:196`) |
| `strnlen` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:452`) |
| `strpbrk` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:51`) |
| `strptime` | time.h | XSI | partial | H | src/libc/time-extra.c, compared with a reference: no `%s`; no `0` or `+` flag and no field width (`%3Y` fails); no sign for `%C`, `%y`, `%Y`, `%G`, `%g`; `%Z` accepts any letters and does not set `tm_isdst`; `%U`, `%V`, `%W`, `%G`, `%g` are parsed and ignored (allowed) |
| `strrchr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:535`) |
| `strsignal` | string.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:820`) |
| `strspn` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:35`) |
| `strstr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:548`) |
| `strtod` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/float-parse.c:528`) |
| `strtof` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/float-parse.c:536`) |
| `strtoimax` | inttypes.h | Base | supported | P | declared, defined in libc |
| `strtok` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:57`) |
| `strtok_r` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:574`) |
| `strtol` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:140`) |
| `strtold` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/float-parse.c:544`) |
| `strtoll` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:105`) |
| `strtoul` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:125`) |
| `strtoull` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:92`) |
| `strtoumax` | inttypes.h | Base | supported | P | declared, defined in libc |
| `strxfrm` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1042`) |
| `strxfrm_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1312`) |
| `swab` | unistd.h | XSI | supported | R | src/libc/xsi-crypto.c: swaps pairs, ignores a trailing odd byte and a non-positive count |
| `swprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `swscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `sysconf` | unistd.h | Base | partial | R | src/libc/posix.c: handles 35 of the 130 `_SC_*` names of the standard; an unknown name sets `EINVAL`, and `HOST_NAME_MAX`, `LINE_MAX`, `NGROUPS_MAX`, `ATEXIT_MAX`, `TZNAME_MAX`, `SYMLOOP_MAX` and the feature-test names (`_SC_ASYNCHRONOUS_IO`, `_SC_BARRIERS`, `_SC_MAPPED_FILES`, `_SC_SPAWN`, ...) are among those not handled |
| `syslog` | syslog.h | XSI | partial | R | src/libc/syslog.c: the `%m` conversion (required) is not provided by the C library's formatter (src/libc/format.c); other behavior as `openlog()` |
| `system` | stdlib.h | Base | supported | P | declared, defined in libc |
| `tan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:97`) |
| `tanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:145`) |
| `tanh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:176`) |
| `tanhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:406`) |
| `tanhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:859`) |
| `tanl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:746`) |
| `tcgetwinsize` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:55`) |
| `tcsetwinsize` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:121`) |
| `tdelete` | search.h | XSI | supported | H | same test as `tsearch()` |
| `telldir` | dirent.h | XSI | supported | R | same as `seekdir()` |
| `textdomain` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:562`) |
| `tfind` | search.h | XSI | supported | H | same test as `tsearch()` |
| `tgamma` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/gamma.c:115`) |
| `tgammaf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/gamma.c:234`) |
| `tgammal` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:988`) |
| `timespec_get` | time.h | Base | supported | P | declared, defined in libc |
| `timezone` | time.h | XSI | supported | R | set by `tzset()` |
| `tmpfile` | stdio.h | Base | supported | P | declared, defined in libc |
| `tmpnam` | stdio.h | Base | supported | P | declared, defined in libc |
| `tolower` | ctype.h | Base | supported | P | declared, defined in libc |
| `tolower_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1350`) |
| `toupper` | ctype.h | Base | supported | P | declared, defined in libc |
| `toupper_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1341`) |
| `towctrans` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:329`) |
| `towctrans_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2079`) |
| `towlower` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:263`) |
| `towlower_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1476`) |
| `towupper` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:273`) |
| `towupper_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1467`) |
| `trunc` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:32`) |
| `truncf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:21`) |
| `truncl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:339`) |
| `tsearch` | search.h | XSI | supported | H | src/libc/search.c: insert, duplicate, find, delete and in-order walk equal the reference |
| `ttyname` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5415`) |
| `ttyname_r` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5433`) |
| `twalk` | search.h | XSI | supported | H | same test as `tsearch()` |
| `tzname` | time.h | XSI | supported | R | set by `tzset()` |
| `tzset` | time.h | XSI | supported | R | src/libc/posix.c: parses a POSIX `TZ` string with the `Mm.w.d`, `Jn` and `n` rules and a US default rule; there is no time zone database, so `TZ=Asia/Tokyo` is read as UTC |
| `ungetc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6818`) |
| `ungetwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `unsetenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:503`) |
| `uselocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:428`) |
| `va_arg` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_copy` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_end` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_start` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `vasprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vdprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vfprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vfscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:227`) |
| `vfwprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `vfwscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `vprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:282`) |
| `vsnprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vsprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, compared with a reference formatter: no `%a`/`%A`; no `L` length (`%Lf` prints the text `%Lf` and leaves the argument unread); no `%n`; no `%n$` positional arguments or `*m$`; `h` and `hh` do not truncate the argument (`%hhx` of 0x1ff prints `1ff`); no `'` flag; `%C` and `%S` (XSI) are missing; the other conversions and flags match the reference |
| `vsscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:178`) |
| `vswprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `vswscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `vwprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `vwscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `wcpcpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:233`) |
| `wcpncpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:253`) |
| `wcrtomb` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1160`) |
| `wcscasecmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:348`) |
| `wcscasecmp_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:363`) |
| `wcscat` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcschr` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:77`) |
| `wcscmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:34`) |
| `wcscoll` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcscoll_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1322`) |
| `wcscpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:55`) |
| `wcscspn` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsdup` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:292`) |
| `wcsftime` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcslcat` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:213`) |
| `wcslcpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:199`) |
| `wcslen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:25`) |
| `wcsncasecmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:316`) |
| `wcsncasecmp_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:382`) |
| `wcsncat` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsncmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:44`) |
| `wcsncpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:64`) |
| `wcsnlen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:275`) |
| `wcsnrtombs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1569`) |
| `wcspbrk` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsrchr` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:88`) |
| `wcsrtombs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1253`) |
| `wcsspn` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsstr` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstod` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstof` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoimax` | stddef.h, inttypes.h | Base | supported | P | declared, defined in libc |
| `wcstok` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstol` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstold` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoll` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstombs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `wcstoul` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoull` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoumax` | stddef.h, inttypes.h | Base | supported | P | declared, defined in libc |
| `wcswidth` | wchar.h | XSI | supported | R | src/libc/wide.c: sums `wcwidth()` |
| `wcsxfrm` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:129`) |
| `wcsxfrm_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1331`) |
| `wctob` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1205`) |
| `wctomb` | stdlib.h | Base | supported | P | declared, defined in libc |
| `wctrans` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:319`) |
| `wctrans_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2061`) |
| `wctype` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:283`) |
| `wctype_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1485`) |
| `wcwidth` | wchar.h | XSI | supported | R | src/libc/wide.c: ranges for combining marks, wide East Asian and emoji blocks; not locale dependent; the environment variable `ZEDBSD_AMBIGUOUS_WIDE` widens ambiguous characters |
| `wmemchr` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemcmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:114`) |
| `wmemcpy` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemmove` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemset` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:105`) |
| `wordexp` | wordexp.h | Base | missing | P | missing: header `<wordexp.h>` does not exist |
| `wordfree` | wordexp.h | Base | missing | P | missing: header `<wordexp.h>` does not exist |
| `wprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `wscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `y0` | math.h | XSI | supported | H | same test as `j0()`; zero gives -Inf, a negative argument gives NaN |
| `y1` | math.h | XSI | supported | H | same test as `j0()` |
| `yn` | math.h | XSI | supported | H | same test as `j0()` |

Summary of the 866 functions: 76 missing, 31 partial, 759 supported.

