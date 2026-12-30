POSIX.1-2024 system interfaces: the C library
=============================================

Status: survey (see [the survey overview](README.md) for the columns, status values and depth)

System interfaces that the C library implements without a dedicated system call: strings, stdio, mathematics, locale, wide characters, regular expressions, time conversion, name resolution and the like.
Source tree compared: the zedBSD tree at commit `a8a987eb1a` (rows read again since: see [Revisions after the survey](README.md#revisions-after-the-survey)). Spec: XSH, the function index of Issue 8.

## How the rows were produced

Each function of the standard's index is looked up in the header it names (the header is preprocessed with GCC under `_XOPEN_SOURCE=800`, `-nostdinc`, `-I include/libc -I include`) and in the symbols of the C library, which was compiled from `src/libc` for x86_64 and read with `llvm-nm`. The libc source that defines the function and the kernel calls (`KERN_SYS_*`) its body uses are recorded. A function is placed in this document by what implements it: a function whose body calls the kernel directly is in [syscalls](syscalls.md), one that the standard groups with threads or realtime facilities is in [threads-realtime](threads-realtime.md), and the rest is in [libc](libc.md). A function that is not defined anywhere is placed by its header.

Depth is `P` (presence) unless a row says `R`: a row marked `R` was read against the reference page, and the gap is stated. The rows of the `XSI` option and of the option groups were judged in the later stages: a row with no read or measured result is depth `P` and its Evidence is the mechanical result; an `n/a` row belongs to an option that zedBSD reports as unsupported (see [options](options.md)).

| Function | Hdr | Code | Status | Depth | Evidence |
| --- | --- | --- | --- | --- | --- |
| `CMPLX` | complex.h | Base | supported | P | defined as a macro in `<complex.h>` |
| `CMPLXF` | complex.h | Base | supported | P | defined as a macro in `<complex.h>` |
| `CMPLXL` | complex.h | Base | supported | P | defined as a macro in `<complex.h>` |
| `a64l` | stdlib.h | XSI | supported | H | `src/libc/random.c:171`: converts up to six characters into a 32-bit value and sign-extends it to `long` (`a64l("zzzzzz")` is -1 where `long` has more than 32 bits); checked in a host test against values computed by hand |
| `abs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `acos` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:323`) |
| `acosf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:438`) |
| `acosh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:271`) |
| `acoshf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:446`) |
| `acoshl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1613`) |
| `acosl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1500`) |
| `aligned_alloc` | stdlib.h | Base | supported | P | declared, defined in libc |
| `alphasort` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5310`) |
| `asctime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7174`) |
| `asctime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7136`) |
| `asin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:266`) |
| `asinf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:418`) |
| `asinh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:221`) |
| `asinhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:426`) |
| `asinhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1597`) |
| `asinl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1484`) |
| `asprintf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `assert` | assert.h | Base | supported | P | defined as a macro in the header |
| `at_quick_exit` | stdlib.h | Base | supported | P | declared, defined in libc |
| `atan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:93`) |
| `atan2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:146`) |
| `atan2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:397`) |
| `atan2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1532`) |
| `atanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/atrig.c:377`) |
| `atanh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:315`) |
| `atanhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:462`) |
| `atanhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1629`) |
| `atanl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1516`) |
| `atexit` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/stdlib-extra.c:128`) |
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
| `bind_textdomain_codeset` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:548`) |
| `bindtextdomain` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:505`) |
| `bsearch` | stdlib.h | Base | supported | P | declared, defined in libc |
| `btowc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1267`). In the POSIX locale (`MB_CUR_MAX` 1) the values 0 to 0xff are 256 single-byte characters, and the wide character has the value of the byte; a UTF-8 locale has only ASCII as single-byte characters; checked in a host test |
| `c16rtomb` | uchar.h | Base | supported | P | declared, defined in libc |
| `c32rtomb` | uchar.h | Base | supported | P | declared, defined in libc |
| `cabs` | complex.h | Base | supported | H | `src/libc/math/complex.c:121`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cabsf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:118`: as `cabs`, in `float` |
| `cabsl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:118`: narrows the parts to `double`, calls `cabs` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `cacos` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `cacosf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `cacosh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `cacoshf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `cacoshl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `cacosl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `calloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1272`) |
| `carg` | complex.h | Base | supported | H | `src/libc/math/complex.c:145`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cargf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:144`: as `carg`, in `float` |
| `cargl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:144`: narrows the parts to `double`, calls `carg` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `casin` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `casinf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `casinh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `casinhf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `casinhl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `casinl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catan` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catanf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catanh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catanhf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catanhl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catanl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `catclose` | nl_types.h | Base | supported | P | declared, defined in libc (`src/libc/catalog.c:322`) |
| `catgets` | nl_types.h | Base | supported | P | declared, defined in libc (`src/libc/catalog.c:283`) |
| `catopen` | nl_types.h | Base | supported | H | declared, defined in libc (`src/libc/catalog.c`); a name with a `/` is a path, any other name is looked for in `NLSPATH` (not used by a process with set-ID privileges) and then in `/usr/share/nls/%L/%N.cat:/usr/share/nls/%N/%L`; an empty name fails with `ENOENT` |
| `cbrt` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:47`) |
| `cbrtf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/cbrt-hypot.c:187`) |
| `cbrtl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1645`) |
| `ccos` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ccosf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ccosh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ccoshf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ccoshl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ccosl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ceil` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:86`) |
| `ceilf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:53`) |
| `ceill` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1024`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `cexp` | complex.h | Base | supported | H | `src/libc/math/complex.c:207`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cexpf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:170`: as `cexp`, in `float` |
| `cexpl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:170`: narrows the parts to `double`, calls `cexp` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `cfgetispeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:213`) |
| `cfgetospeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:224`) |
| `cfsetispeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:235`) |
| `cfsetospeed` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:256`) |
| `cimag` | complex.h | Base | supported | H | `src/libc/math/complex.c:80`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cimagf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:45`: as `cimag`, in `float` |
| `cimagl` | complex.h | Base | supported | H | `src/libc/math/complex-long-double.c:45`: works on the `long double` parts |
| `clearerr` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:264`) |
| `clock` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7640`); kernel call `times` |
| `clog` | complex.h | Base | supported | H | `src/libc/math/complex.c:331`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `clogf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:202`: as `clog`, in `float` |
| `clogl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:202`: narrows the parts to `double`, calls `clog` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `closedir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5452`) |
| `closelog` | syslog.h | XSI | supported | R | src/libc/syslog.c |
| `confstr` | unistd.h | Base | supported | H | `src/libc/sysconf.c:516`: handles all 33 `_CS_*` names; the names of the compilation environments (`_CS_POSIX_V7_*`, `_CS_POSIX_V8_*`) give the empty string, so `getconf POSIX_V8_THREADS_CFLAGS` (which prints `-pthread`) and `confstr(_CS_POSIX_V8_THREADS_CFLAGS)` (empty) disagree. Checked in a host test |
| `conj` | complex.h | Base | supported | H | `src/libc/math/complex.c:96`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `conjf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:61`: as `conj`, in `float` |
| `conjl` | complex.h | Base | supported | H | `src/libc/math/complex-long-double.c:61`: works on the `long double` parts |
| `copysign` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:138`) |
| `copysignf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:157`) |
| `copysignl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:671`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `cos` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:81`) |
| `cosf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:129`) |
| `cosh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:123`) |
| `coshf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:386`) |
| `coshl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1565`) |
| `cosl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1452`) |
| `cpow` | complex.h | Base | supported | H | `src/libc/math/complex.c:584`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cpowf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:266`: as `cpow`, in `float` |
| `cpowl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:266`: narrows the parts to `double`, calls `cpow` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `cproj` | complex.h | Base | supported | H | `src/libc/math/complex.c:171`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `cprojf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:87`: as `cproj`, in `float` |
| `cprojl` | complex.h | Base | supported | H | `src/libc/math/complex-long-double.c:87`: works on the `long double` parts |
| `creal` | complex.h | Base | supported | H | `src/libc/math/complex.c:64`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `crealf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:29`: as `creal`, in `float` |
| `creall` | complex.h | Base | supported | H | `src/libc/math/complex-long-double.c:29`: works on the `long double` parts |
| `crypt` | unistd.h | XSI | supported | H | `src/libc/crypt.c:87`: a setting that begins with `$6$` selects SHA-512 (with `rounds=`); a setting that begins with two characters of `./0-9A-Za-z` selects the traditional DES crypt (the first 8 bytes of the key; the result is the two salt characters and 11 characters); any other setting fails with `EINVAL`. The DES core (src/libc/des.c) is shared with `encrypt` and `setkey`. Checked in a host test against known DES results |
| `csin` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csinf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csinh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csinhf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csinhl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csinl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `csqrt` | complex.h | Base | supported | H | `src/libc/math/complex.c:443`: checked in a host test against the special values of C17 Annex G and against finite values computed with 300-bit arithmetic |
| `csqrtf` | complex.h | Base | supported | H | `src/libc/math/complex-float.c:234`: as `csqrt`, in `float` |
| `csqrtl` | complex.h | Base | partial | H | `src/libc/math/complex-long-double.c:234`: narrows the parts to `double`, calls `csqrt` and widens the result, so the precision and the range are those of `double` (a value beyond the range of `double` becomes an infinity or zero) |
| `ctan` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctanf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctanh` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctanhf` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctanhl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctanl` | complex.h | Base | partial | P | declared in `<complex.h>`, not defined in the C library: a program that calls it fails to link |
| `ctermid` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:353`) |
| `ctime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7210`) |
| `ctime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7191`) |
| `daylight` | time.h | XSI | supported | R | set by `tzset()` |
| `dbm_clearerr` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_close` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_delete` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_error` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_fetch` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_firstkey` | ndbm.h | XSI | supported | R | src/libc/ndbm.c: iterates in insertion order |
| `dbm_nextkey` | ndbm.h | XSI | supported | R | src/libc/ndbm.c |
| `dbm_open` | ndbm.h | XSI | supported | H | `src/libc/ndbm.c:141`: follows the rules of `open`: `O_RDONLY`, `O_WRONLY` and `O_RDWR` (a write-only database is read too), `O_CREAT` with the mode (the umask applies), `O_EXCL` (a file this call created is removed again when the other one exists), `O_TRUNC`, `O_CLOEXEC`; `O_SYNC` and `O_DSYNC` are not passed to `open`, because every store ends with `fsync`; other flags are ignored. The database is read whole into memory, and the file format is private (`ZDBM`), not compatible with other implementations. A lock between processes is not implemented (the standard says these functions do not protect against access by several users). Run in a host test against a fake file system; not run on a target |
| `dbm_store` | ndbm.h | XSI | supported | H | `src/libc/ndbm.c:276`: writes the whole database to a temporary file, gives it the mode of the `.pag` file and renames it over `.pag`, so the mode is kept and the owner becomes the last writer; the cost of a store grows with the size of the database. No locking between processes: concurrent writers can lose each other's changes, which the standard allows |
| `dcgettext` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dcgettext_l` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dcngettext` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dcngettext_l` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dgettext` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dgettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:912`) |
| `difftime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7124`) |
| `dirfd` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5522`) |
| `dirname` | libgen.h | XSI | supported | H | src/libc/libgen.c: same test as `basename()`; `dirname("//")` returns `/`, which is allowed |
| `div` | stdlib.h | Base | supported | P | declared, defined in libc |
| `dladdr` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:190`) |
| `dlclose` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:226`) |
| `dlerror` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:261`) |
| `dlopen` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:38`) |
| `dlsym` | dlfcn.h | Base | supported | P | declared, defined in libc (`src/libc/dlfcn.c:113`) |
| `dngettext` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dngettext_l` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); as `gettext`, including `NLSPATH` |
| `dprintf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `drand48` | stdlib.h | XSI | supported | H | src/libc/random48.c: identical to a reference LCG over `srand48`, `seed48`, `lcong48` sequences (16 values) |
| `duplocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:429`) |
| `encrypt` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/xsi-crypto.c:55`) |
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
| `erfcl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1694`) |
| `erff` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/erf.c:152`) |
| `erfl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1678`) |
| `errno` | errno.h | Base | supported | P | defined as a macro in the header |
| `execl` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3687`) |
| `execle` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3706`) |
| `execlp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3725`) |
| `execv` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3634`) |
| `execvp` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:3651`) |
| `exit` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7768`) |
| `exp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:155`) |
| `exp2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:205`) |
| `exp2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:362`) |
| `exp2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1323`) |
| `expf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:342`) |
| `expl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1307`) |
| `expm1` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:269`) |
| `expm1f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/exp.c:382`) |
| `expm1l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1339`) |
| `fabs` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:116`) |
| `fabsf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:127`) |
| `fabsl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:651`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fclose` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5826`) |
| `fdim` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:462`) |
| `fdimf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:489`) |
| `fdiml` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:831`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fdopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5663`) |
| `fdopendir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5203`) |
| `feclearexcept` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:42`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fegetenv` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:61`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fegetexceptflag` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:81`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fegetround` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:102`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `feholdexcept` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:119`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `feof` | stdio.h | Base | supported | P | declared, defined in libc |
| `feraiseexcept` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:141`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `ferror` | stdio.h | Base | supported | P | declared, defined in libc |
| `fesetenv` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:162`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fesetexceptflag` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:197`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fesetround` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:223`); currently accepts only `FE_TONEAREST` and refuses directed modes; host-tested on x86_64 |
| `fetestexcept` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:263`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `feupdateenv` | fenv.h | Base | supported | H | declared, defined in libc (`src/libc/fenv.c:286`); uses hardware registers on x86_64, arm64 and riscv64, software cell on other targets; host-tested on x86_64 |
| `fflush` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5870`) |
| `ffs` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `ffsl` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `ffsll` | strings.h | XSI | supported | R | src/libc/string-extra.c |
| `fgetc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:227`) |
| `fgetpos` | stdio.h | Base | supported | P | declared, defined in libc |
| `fgets` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6148`) |
| `fgetwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:569`) |
| `fgetws` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `fileno` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5057`) |
| `flockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:31`) |
| `floor` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:68`) |
| `floorf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:37`) |
| `floorl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1004`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fma` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/fma.c:44`) |
| `fmaf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/fma.c:155`) |
| `fmal` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1255`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fmax` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:394`) |
| `fmaxf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:428`) |
| `fmaxl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:808`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fmemopen` | stdio.h | Base | supported | H | `src/libc/memstream.c:126`: `r`, `w`, `a` with at most one `b` and one `+`; other modes fail with `EINVAL`; a null `buf` allocates `size` bytes; a size of 0 is `EINVAL`; the stream is unbuffered, a write past the buffer fails with `ENOSPC`, and a seek past it fails with `EINVAL`. After a read, a write on an `a+` stream goes to the end, but `ftell` then counts from the earlier position. Checked in a host test (473 checks over the three functions); the target run is not done |
| `fmin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:326`) |
| `fminf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:360`) |
| `fminl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:785`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fmod` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:55`) |
| `fmodf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:182`) |
| `fmodl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1184`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fmtmsg` | fmtmsg.h | XSI | supported | H | `src/libc/fmtmsg.c:84`: returns `MM_OK`, `MM_NOMSG` (only standard error failed), `MM_NOCON` (only the console failed) or `MM_NOTOK` (every requested output failed); `MSGVERB` is read as a colon-separated list of the keywords `label`, `severity`, `text`, `action` and `tag` (an unset, empty or malformed value selects every component); the severities are the four standard names (`MM_NOSEV` and other values have none); the console is `/dev/console`. Checked in a host test with a fake console |
| `fnmatch` | fnmatch.h | Base | supported | R | declared, defined in libc (`src/libc/fnmatch.c:533`). The string and the pattern are read as characters of the locale in use: `?` is one character, `*` goes on one character at a time, and an ordinary character matches the character with the same code (all of its bytes); a byte that is no character in the locale is a unit of its own that `?`, `*` and a negated list match and that only the same byte matches (XCU 2.14 leaves such a string unspecified), and it is in no class and no range. A bracket expression handles `[.x.]`, `[.ch.]` (a collating element of the locale, the longest that matches), `[=a=]` (every character with the weight of `a` at the first level of the locale) and ranges by code point; a name that is no character or element matches nothing. `[:name:]` asks `wctype` and `iswctype`, so it holds for a character beyond one byte and for a class the locale defines with `charclass`; a name the locale does not have is an empty class. With `FNM_CASEFOLD` an ordinary character and a range end are folded with `towlower`, and a class holds a character whose `towlower` or `towupper` is in it. Checked in a host test; not run on a target |
| `fopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5576`) |
| `fpathconf` | unistd.h | Base | supported | H | `src/libc/sysconf.c:475`: the same table as `pathconf()` |
| `fpclassify` | math.h | Base | supported | P | defined as a macro in the header |
| `fprintf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `fputc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:219`) |
| `fputs` | stdio.h | Base | supported | P | declared, defined in libc |
| `fputwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:553`) |
| `fputws` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `fread` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5910`) |
| `free` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1292`) |
| `freeaddrinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:301`) |
| `freelocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:456`) |
| `freopen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6789`) |
| `frexp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:614`) |
| `frexpf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:645`) |
| `frexpl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:894`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `fscanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:372`) |
| `fseek` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6189`) |
| `fseeko` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6327`) |
| `fsetpos` | stdio.h | Base | supported | P | declared, defined in libc |
| `ftell` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6291`) |
| `ftello` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6353`) |
| `ftok` | sys/ipc.h | XSI | supported | R | src/libc/xsi-process.c: combines the project byte, the device and the inode |
| `ftrylockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:63`) |
| `funlockfile` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:86`) |
| `fwide` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:539`) |
| `fwprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (the wide format is converted to a byte format first, `src/libc/wide-extra.c`, and the printf core in `src/libc/format.c` then counts characters, not bytes: the width and the precision of `%s`, `%ls` and `%c` and the value `%n` stores are in characters, and the call returns the number of characters written, or `EOF` with `errno` set when a character has no multibyte form or the count does not fit an `int` (`EOVERFLOW`)) |
| `fwrite` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6020`) |
| `fwscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc; reads through `vfwscanf()`, so its limits hold (see there) |
| `gai_strerror` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:320`) |
| `getaddrinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:225`) |
| `getc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6098`) |
| `getc_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:238`) |
| `getchar` | stdio.h | Base | supported | P | declared, defined in libc |
| `getchar_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:244`) |
| `getdate` | time.h | XSI | supported | H | `src/libc/getdate.c:78`: reads the templates of the file that `DATEMSK` names; sets `getdate_err` 1 to 4 for the file, 7 when no template matches and 8 for an invalid result; 5 (read error) and 6 (memory) are set but a host test could not provoke them. Where the standard is silent, a year alone is January 1 of that year and a day alone is that day of the current month; a blank line of the file is not a template. Checked in a host test |
| `getdate_err` | time.h | XSI | supported | H | `src/libc/getdate.c:43`: set by `getdate()` (see there) |
| `getdelim` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd.c:577`) |
| `getenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/environment.c:98`) |
| `getgrent` | grp.h | XSI | supported | R | src/libc/account.c |
| `getgrgid` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:282`) |
| `getgrgid_r` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:237`) |
| `getgrnam` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:261`) |
| `getgrnam_r` | grp.h | Base | supported | P | declared, defined in libc (`src/libc/account.c:213`) |
| `gethostent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2091`) |
| `gethostid` | unistd.h | XSI | supported | R | src/libc/xsi-process.c: reads `/etc/hostid`, otherwise a hash of the host name |
| `gethostname` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4480`) |
| `getline` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd.c:648`) |
| `getlocalename_l` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:369`) |
| `getlogin` | unistd.h | Base | supported | H | `src/libc/getlogin.c:45`: the first of the descriptors 0, 1 and 2 that is a terminal gives the line (the part of its `ttyname_r` path after the last slash); the name is the `ut_user` of the last `USER_PROCESS` record of that line in `/var/run/utmp`, read with a descriptor of its own, so the position of `getutxent` is not moved. It fails with `ENOTTY` when none of the three is a terminal and with `ENOENT` when the line has no user; the result is a static string that the next call overwrites (it is not thread-safe, which the standard allows). `login`, `getty`, `sshd` and the desktop session daemon write the records. Checked in a host test with a fake database; not run on a target |
| `getlogin_r` | unistd.h | Base | supported | H | `src/libc/getlogin.c:69`: the first of the descriptors 0, 1 and 2 that is a terminal gives the line (the part of its `ttyname_r` path after the last slash); the name is the `ut_user` of the last `USER_PROCESS` record of that line in `/var/run/utmp`, read with a descriptor of its own, so the position of `getutxent` is not moved. It fails with `ENOTTY` when none of the three is a terminal and with `ENOENT` when the line has no user; a null buffer is `EINVAL` and a buffer that is too small is `ERANGE`. `login`, `getty`, `sshd` and the desktop session daemon write the records. Checked in a host test with a fake database; not run on a target |
| `getnameinfo` | sys/socket.h, netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:370`) |
| `getnetbyaddr` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2632`) |
| `getnetbyname` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2618`) |
| `getnetent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2608`) |
| `getopt` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:263`) |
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
| `getsubopt` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/stdlib-extra.c:716`) |
| `gettext` | libintl.h | Base | supported | H | declared, defined in libc (`src/libc/locale.c`); looks in the templates of `NLSPATH` first (XSI; not used by a process with set-ID privileges; the first valid catalog decides, with a translation or the message itself), then in `LANGUAGE`, then in the directory of the domain; limits: the 16 catalogs the library keeps are never given up, so a program that reads more distinct files finds no later catalog, and a template without a directory (`%N` alone) is kept by its relative name, so a catalog is not read again after `chdir` |
| `gettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:924`) |
| `getutxent` | utmpx.h | XSI | supported | R | src/libc/utmpx.c |
| `getutxid` | utmpx.h | XSI | supported | H | `src/libc/utmpx.c:156`: reads forward from the current position to the next record that matches the key: a key of type `BOOT_TIME`, `OLD_TIME` or `NEW_TIME` matches a record of the same type, and a key of type `INIT_PROCESS`, `LOGIN_PROCESS`, `USER_PROCESS` or `DEAD_PROCESS` matches a record of one of those four types with the same `ut_id`; any other key matches nothing |
| `getutxline` | utmpx.h | XSI | supported | R | src/libc/utmpx.c: matches `LOGIN_PROCESS` and `USER_PROCESS` by line |
| `getwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `getwchar` | wchar.h | Base | supported | P | declared, defined in libc |
| `glob` | glob.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd-glob.c:674`). Each component is matched with `fnmatch`; the names of a directory are sorted with `strcoll`, and names that collate equal by their bytes (XSH `glob`, XCU 2.14.3). Checked in a host test |
| `globfree` | glob.h | Base | supported | P | declared, defined in libc (`src/libc/openbsd-glob.c:761`) |
| `gmtime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6919`) |
| `gmtime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6871`) |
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
| `hypotl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1661`) |
| `iconv` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:502`) |
| `iconv_close` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:639`) |
| `iconv_open` | iconv.h | Base | supported | P | declared, defined in libc (`src/libc/iconv.c:463`) |
| `if_freenameindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1194`) |
| `if_indextoname` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1082`) |
| `if_nameindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1117`) |
| `if_nametoindex` | net/if.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:1047`) |
| `ilogb` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:518`) |
| `ilogbf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:554`) |
| `ilogbl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:856`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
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
| `isalnum_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1928`) |
| `isalpha` | ctype.h | Base | supported | P | declared, defined in libc |
| `isalpha_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1946`) |
| `isatty` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4443`) |
| `isblank` | ctype.h | Base | supported | P | declared, defined in libc |
| `isblank_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1964`) |
| `iscntrl` | ctype.h | Base | supported | P | declared, defined in libc |
| `iscntrl_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1982`) |
| `isdigit` | ctype.h | Base | supported | P | declared, defined in libc |
| `isdigit_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2000`) |
| `isfinite` | math.h | Base | supported | P | defined as a macro in the header |
| `isgraph` | ctype.h | Base | supported | P | declared, defined in libc |
| `isgraph_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2018`) |
| `isgreater` | math.h | Base | supported | P | defined as a macro in the header |
| `isgreaterequal` | math.h | Base | supported | P | defined as a macro in the header |
| `isinf` | math.h | Base | supported | P | defined as a macro in the header |
| `isless` | math.h | Base | supported | P | defined as a macro in the header |
| `islessequal` | math.h | Base | supported | P | defined as a macro in the header |
| `islessgreater` | math.h | Base | supported | P | defined as a macro in the header |
| `islower` | ctype.h | Base | supported | P | declared, defined in libc |
| `islower_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2036`) |
| `isnan` | math.h | Base | supported | P | defined as a macro in the header |
| `isnormal` | math.h | Base | supported | P | defined as a macro in the header |
| `isprint` | ctype.h | Base | supported | P | declared, defined in libc |
| `isprint_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2054`) |
| `ispunct` | ctype.h | Base | supported | P | declared, defined in libc |
| `ispunct_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2072`) |
| `isspace` | ctype.h | Base | supported | P | declared, defined in libc |
| `isspace_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2090`) |
| `isunordered` | math.h | Base | supported | P | defined as a macro in the header |
| `isupper` | ctype.h | Base | supported | P | declared, defined in libc |
| `isupper_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2108`) |
| `iswalnum` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswalnum_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2144`) |
| `iswalpha` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswalpha_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1460`) |
| `iswblank` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; in a UTF-8 locale without class tables, the characters of `iswspace` that do not end a line; checked in a host test (tests/libc-wide-space-host-test.sh) |
| `iswblank_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1469`) |
| `iswcntrl` | wctype.h | Base | supported | P | declared, defined in libc; the line and paragraph separators U+2028 and U+2029 are controls in a UTF-8 locale; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswcntrl_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1478`) |
| `iswctype` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:502`) |
| `iswctype_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1559`) |
| `iswdigit` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswdigit_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1487`) |
| `iswgraph` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswgraph_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1496`) |
| `iswlower` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswlower_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1505`) |
| `iswprint` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswprint_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1514`) |
| `iswpunct` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswpunct_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1523`) |
| `iswspace` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; in a UTF-8 locale without class tables, Unicode's White_Space (U+0085 with it) less the no-break spaces U+00A0, U+2007 and U+202F; checked in a host test (tests/libc-wide-space-host-test.sh) |
| `iswspace_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1532`) |
| `iswupper` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswupper_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1541`) |
| `iswxdigit` | wctype.h | Base | supported | P | declared, defined in libc; in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff belong to no class; checked in a host test |
| `iswxdigit_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1550`) |
| `isxdigit` | ctype.h | Base | supported | P | declared, defined in libc |
| `isxdigit_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2126`) |
| `j0` | math.h | XSI | supported | H | src/libc/math/bessel.c: equal to a reference to 9 digits at 13 arguments (0, small, large, negative) |
| `j1` | math.h | XSI | supported | H | same test as `j0()` |
| `jn` | math.h | XSI | supported | H | same test as `j0()` (n = 3) |
| `jrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `kill_dependency` | stdatomic.h | Base | supported | P | defined as a macro in the header |
| `l64a` | stdlib.h | XSI | supported | H | `src/libc/random.c:215`: encodes the low 32 bits of the argument (`l64a(0x100000000)` is the empty string, `l64a(1)` is `/`); checked in a host test against values computed by hand |
| `labs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `lcong48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `ldexp` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:736`) |
| `ldexpf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:753`) |
| `ldexpl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:938`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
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
| `llrintl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1128`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `llround` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:229`) |
| `llroundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:166`) |
| `llroundl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1166`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `localeconv` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:996`) |
| `localtime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7065`) |
| `localtime_r` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7015`) |
| `lockf` | unistd.h | XSI | supported | R | src/libc/posix.c: wraps `fcntl` record locks; `F_TEST` reports `EACCES` |
| `log` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:138`) |
| `log10` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:184`) |
| `log10f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:297`) |
| `log10l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1387`) |
| `log1p` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:211`) |
| `log1pf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:313`) |
| `log1pl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1403`) |
| `log2` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:158`) |
| `log2f` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:281`) |
| `log2l` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1371`) |
| `logb` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:570`) |
| `logbf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:598`) |
| `logbl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:874`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `logf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/log.c:265`) |
| `logl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1355`) |
| `longjmp` | setjmp.h | Base | supported | P | declared, defined in libc (`src/libc/setjmp.c:69`) |
| `lrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `lrint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:154`) |
| `lrintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:118`) |
| `lrintl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1108`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `lround` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:205`) |
| `lroundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:150`) |
| `lroundl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1148`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `lsearch` | search.h | XSI | supported | H | src/libc/search.c: gave the reference result |
| `malloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1262`) |
| `mblen` | stdlib.h | Base | supported | P | declared, defined in libc |
| `mbrlen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1185`) |
| `mbrtoc16` | uchar.h | Base | supported | P | declared, defined in libc |
| `mbrtoc32` | uchar.h | Base | supported | P | declared, defined in libc |
| `mbrtowc` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1109`). In the POSIX locale (`MB_CUR_MAX` 1) the values 0 to 0xff are 256 single-byte characters, and the wide character has the value of the byte; a UTF-8 locale has only ASCII as single-byte characters; checked in a host test |
| `mbsinit` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1095`) |
| `mbsnrtowcs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1604`) |
| `mbsrtowcs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1312`) |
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
| `mktime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7082`); a time the clock skipped is read with the offset from before the change, a time that happened twice takes the earlier instant unless `tm_isdst` asks for the other |
| `modf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:820`) |
| `modff` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:854`) |
| `modfl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:694`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `mrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `nan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:178`) |
| `nanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:191`) |
| `nanl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:719`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `nearbyint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:138`) |
| `nearbyintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:102`) |
| `nearbyintl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1086`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `newlocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:390`) |
| `nextafter` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:204`) |
| `nextafterf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:233`) |
| `nextafterl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:739`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `nexttoward` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:263`) |
| `nexttowardf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:295`) |
| `nexttowardl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:762`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `nftw` | ftw.h | XSI | supported | H | `src/libc/ftw.c:66`: with `FTW_CHDIR` the process changes its working directory to each directory while it reports the files in it and returns to the starting directory at the end (one more descriptor is held for that); `FTW_PHYS`, `FTW_DEPTH`, `FTW_MOUNT` and `FTW_XDEV` are handled; the `fd_limit` argument is checked but not used (allowed); a path of `PATH_MAX` (4096) bytes or more fails with `ENAMETOOLONG`; every directory level holds its `DIR` open until the level ends (the `fd_limit` argument is not used), so a tree deeper than the open descriptors allow reports the directories below that depth as `FTW_DNR`; a symbolic-link loop is not detected without `FTW_PHYS` |
| `ngettext` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:960`) |
| `ngettext_l` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:966`) |
| `nl_langinfo` | langinfo.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1049`) |
| `nl_langinfo_l` | langinfo.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1740`) |
| `nrand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `ntohl` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:754`) |
| `ntohs` | arpa/inet.h | Base | supported | P | declared, defined in libc (`src/libc/socket.c:719`) |
| `open_memstream` | stdio.h, wchar.h | Base | supported | H | `src/libc/memstream.c:265`: the buffer grows; `*bufp` and `*sizep` are current after `fflush` and `fclose`; the size does not count the terminating null byte. Checked in a host test; the target run is not done |
| `open_wmemstream` | stdio.h, wchar.h | Base | supported | H | `src/libc/memstream.c:326`: as `open_memstream`, counted in wide characters (the multibyte form that stdio passes is converted back with `mbrtowc`); `ftell` counts bytes, not wide characters, once a character outside ASCII was written; `fseek` takes wide characters. Checked in a host test; the target run is not done |
| `opendir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5171`) |
| `openlog` | syslog.h | XSI | supported | R | src/libc/syslog.c: sends datagrams to `/run/log`; `LOG_PID`, `LOG_CONS`, `LOG_NDELAY`, `LOG_PERROR` honored; messages dropped when the daemon is behind are counted |
| `optarg` | unistd.h | Base | supported | P | declared, defined in libc |
| `opterr` | unistd.h | Base | supported | P | declared, defined in libc |
| `optind` | unistd.h | Base | supported | P | declared, defined in libc |
| `optopt` | unistd.h | Base | supported | P | declared, defined in libc |
| `pathconf` | unistd.h | Base | supported | H | `src/libc/sysconf.c:429`: handles all 23 `_PC_*` names; `_PC_PATH_MAX` is `PATH_MAX` (4096) and is 256 on the FAT and overlay file systems, whose drivers keep a path inside one volume in 255 bytes and a terminator, and `_PC_ASYNC_IO` is 1; `_PC_FILESIZEBITS` is the smaller of the file system's value and the bits of `off_t`, `_PC_SYMLINK_MAX` is 4095 (`PATH_MAX - 1`) on every file system, because the system call takes a target in a buffer of `PATH_MAX` bytes with the terminator, `_PC_TIMESTAMP_RESOLUTION` is one day in nanoseconds on FAT and 1 elsewhere, and `errno` is restored after a successful call. Checked in a host test |
| `pclose` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5792`) |
| `perror` | stdio.h | Base | supported | P | declared, defined in libc |
| `popen` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5712`) |
| `posix_memalign` | stdlib.h | ADV | supported | R | src/libc/stdlib-extra.c |
| `posix_spawn_file_actions_addchdir` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3126`) |
| `posix_spawn_file_actions_addclose` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3034`) |
| `posix_spawn_file_actions_adddup2` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3060`) |
| `posix_spawn_file_actions_addfchdir` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3158`) |
| `posix_spawn_file_actions_addopen` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3088`) |
| `posix_spawn_file_actions_destroy` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3018`) |
| `posix_spawn_file_actions_init` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3002`) |
| `posix_spawnattr_destroy` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3311`) |
| `posix_spawnattr_init` | spawn.h | SPN | supported | P | declared, defined in libc (`src/libc/posix.c:3295`) |
| `pow` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/pow.c:54`) |
| `powf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/pow.c:157`) |
| `powl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1419`) |
| `printf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `psiginfo` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:713`) |
| `psignal` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:698`) |
| `putc` | stdio.h | Base | supported | P | declared, defined in libc |
| `putc_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:250`) |
| `putchar` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:156`) |
| `putchar_unlocked` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:256`) |
| `putenv` | stdlib.h | XSI | supported | R | `src/libc/environment.c:276`: the caller's string becomes the entry; `EINVAL` without `=` or with an empty name |
| `puts` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/stdio.c:162`) |
| `pututxline` | utmpx.h | XSI | supported | H | `src/libc/utmpx.c:227`: searches as `getutxid` does, forward from the current position (the record that the last read returned is tried first), replaces the matching record or appends one, locks the file for the write and calls `fsync`. A record before the current position is not found, so a caller that wants the whole file searched calls `setutxent` first |
| `putwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `putwchar` | wchar.h | Base | supported | P | declared, defined in libc |
| `qsort` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/sort.c:98`) |
| `qsort_r` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/sort.c:127`) |
| `quick_exit` | stdlib.h | Base | supported | P | declared, defined in libc |
| `rand` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:165`) |
| `random` | stdlib.h | XSI | supported | H | src/libc/random.c: output equals a reference additive-feedback generator for three seeds |
| `readdir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5245`); kernel call `getdents` |
| `readdir_r` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5279`) |
| `realloc` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/heap.c:1282`) |
| `reallocarray` | stdlib.h | Base | supported | P | declared, defined in libc |
| `realpath` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/realpath.c:20`) |
| `regcomp` | regex.h | Base | supported | R | declared, defined in libc (`src/libc/regex/rx-api.c:91`); the bracket expression follows the locale: `[.x.]`, `[.ch.]` (a collating element), `[=a=]` (an equivalence class) and `REG_ECOLLATE` for a name that is none, and the positions of the groups follow the rules of the standard, as described in [environment](environment.md) Regular expressions; a range is by code point |
| `regerror` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/rx-error.c:63`) |
| `regexec` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/rx-api.c:137`) |
| `regfree` | regex.h | Base | supported | P | declared, defined in libc (`src/libc/regex/rx-api.c:180`) |
| `remainder` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:99`) |
| `remainderf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:199`) |
| `remainderl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1207`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `remove` | stdio.h | Base | supported | P | declared, defined in libc |
| `remque` | search.h | XSI | supported | H | same test as `insque()` |
| `remquo` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/remainder.c:118`) |
| `remquof` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:216`) |
| `remquol` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1231`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `rename` | stdio.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1693`); kernel call `rename` |
| `renameat` | stdio.h, fcntl.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:1711`); kernel call `renameat` |
| `rewind` | stdio.h | Base | supported | P | declared, defined in libc |
| `rewinddir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5475`) |
| `rint` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:121`) |
| `rintf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:85`) |
| `rintl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1064`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `round` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:104`) |
| `roundf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:69`) |
| `roundl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1044`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `scalbln` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:770`) |
| `scalblnf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:795`) |
| `scalblnl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:961`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `scalbn` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:662`) |
| `scalbnf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/classify.c:699`) |
| `scalbnl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:915`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `scandir` | dirent.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:5327`) |
| `scanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:410`) |
| `secure_getenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:367`) |
| `seed48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `seekdir` | dirent.h | XSI | supported | R | src/libc/posix.c: `readdir` reads up to 16 records per kernel call, and one per call once `telldir` was called; a `telldir` position is the exact offset of the next entry, found by reading again when that entry is inside the records already read; among the mount points listed first, and on a descriptor that cannot report its offset, it is instead the offset the stream was last moved to and the entries to step over from it, kept in the stream until `rewinddir`, which shifts when an entry before it is removed; `seekdir` seeks to the offset and steps over the entries |
| `setbuf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6711`) |
| `setenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/environment.c:132`); the environment array grows as variables are set, with no fixed limit (a string that `getenv` returned stays valid, because no function frees a replaced string) |
| `setgrent` | grp.h | XSI | supported | R | src/libc/account.c: reads `/etc/group` |
| `sethostent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2061`) |
| `setjmp` | setjmp.h | Base | supported | P | defined as a macro in the header |
| `setkey` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/xsi-crypto.c:32`) |
| `setlocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:329`) |
| `setlogmask` | syslog.h | XSI | supported | R | src/libc/syslog.c |
| `setnetent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2590`) |
| `setprotoent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:2435`) |
| `setpwent` | pwd.h | XSI | supported | R | src/libc/account.c: reads `/etc/passwd` |
| `setservent` | netdb.h | Base | supported | P | declared, defined in libc (`src/libc/resolver.c:1674`) |
| `setstate` | stdlib.h | XSI | supported | R | src/libc/random.c: validates the header word of the state; `EINVAL` on a bad one |
| `setutxent` | utmpx.h | XSI | supported | R | `src/libc/utmpx.c:76`: the database is `/var/run/utmp` (`_PATH_UTMP`) |
| `setvbuf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6645`) |
| `sig2str` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:596`) |
| `sigaddset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:371`) |
| `sigdelset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:391`) |
| `sigemptyset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:333`) |
| `sigfillset` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:352`) |
| `sigismember` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:411`) |
| `siglongjmp` | setjmp.h | Base | supported | P | declared, defined in libc (`src/libc/setjmp.c:91`) |
| `signal` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:310`) |
| `signbit` | math.h | Base | supported | P | defined as a macro in the header |
| `signgam` | math.h | XSI | supported | H | src/libc/math/gamma.c: set by `lgamma()` (-1 for a negative gamma) |
| `sigsetjmp` | setjmp.h | Base | supported | P | defined as a macro in the header |
| `sin` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:65`) |
| `sinf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:113`) |
| `sinh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:56`) |
| `sinhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:366`) |
| `sinhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1549`) |
| `sinl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1436`) |
| `sleep` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:2800`) |
| `snprintf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `sprintf` | stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `sqrt` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/sqrt.c:71`) |
| `sqrtf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/sqrt.c:109`) |
| `sqrtl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:1283`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `srand` | stdlib.h | Base | supported | P | declared, defined in libc |
| `srand48` | stdlib.h | XSI | supported | H | same test as `drand48()` |
| `srandom` | stdlib.h | XSI | supported | H | src/libc/random.c: same test as `random()` |
| `sscanf` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:275`) |
| `stderr` | stdio.h | Base | supported | P | declared, defined in libc |
| `stdin` | stdio.h | Base | supported | P | declared, defined in libc |
| `stdout` | stdio.h | Base | supported | P | declared, defined in libc |
| `stpcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:613`) |
| `stpncpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:635`) |
| `str2sig` | signal.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:634`) |
| `strcasecmp` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:119`) |
| `strcasecmp_l` | strings.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:145`) |
| `strcat` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:506`) |
| `strchr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:523`) |
| `strcmp` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:461`) |
| `strcoll` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1170`) |
| `strcoll_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1404`) |
| `strcpy` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:484`) |
| `strcspn` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:43`) |
| `strdup` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:562`) |
| `strerror` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:573`) |
| `strerror_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:655`) |
| `strerror_r` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:598`) |
| `strfmon` | monetary.h | Base | supported | H | `src/libc/strfmon.c:192`: the conversions `%i` and `%n` with the flags `=f`, `^`, `+`, `(`, `!`, `-`, the field width, the left precision `#n` and the right precision `.p`; the values of `LC_MONETARY` are read with `nl_langinfo`, not `localeconv`. A fraction-digits value that the locale leaves unset is 2; a conversion that does not fit fails with `E2BIG`. Checked in a host test with a table of locales |
| `strfmon_l` | monetary.h | Base | supported | H | `src/libc/strfmon.c:217`: as `strfmon`, with the `LC_MONETARY` of the given locale (read with `nl_langinfo_l`) |
| `strftime` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7620`); `%z` and `%Z` use `tm_gmtoff` and `tm_zone` when the broken-down time has a `tm_zone`, and the current zone when it has none |
| `strftime_l` | time.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:7227`) |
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
| `strptime` | time.h | XSI | supported | H | `src/libc/strptime.c:186`: `%s`; the `0` and `+` flags and a field width (the width is the most bytes a conversion reads); a sign before `%C %y %Y %G %g`; `%Z` sets `tm_isdst` for the two names of the local zone and accepts any other run of letters without setting it; `%U`, `%V`, `%W`, `%G` and `%g` are parsed and ignored (allowed); a negative century combines with a two-digit year as `century * 100 - year` (the standard does not say). Checked in a host test |
| `strrchr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:535`) |
| `strsignal` | string.h | Base | supported | P | declared, defined in libc (`src/libc/signal.c:861`) |
| `strspn` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:35`) |
| `strstr` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string.c:548`) |
| `strtod` | stdlib.h | Base | supported | H | declared, defined in libc (`src/libc/float-parse.c:231`): run in a host test against values computed with MPFR; tininess is decided after rounding, so a text such as "2.2250738585072012e-308", which gives the smallest normal `double`, still sets `ERANGE` and raises `FE_UNDERFLOW` |
| `strtof` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/float-parse.c:204`) |
| `strtoimax` | inttypes.h | Base | supported | P | declared, defined in libc |
| `strtok` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:57`) |
| `strtok_r` | string.h | Base | supported | P | declared, defined in libc (`src/libc/string-extra.c:574`) |
| `strtol` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:140`) |
| `strtold` | stdlib.h | Base | supported | H | declared, defined in libc (`src/libc/float-parse.c:258`): rounds the text once to `long double` (x87 on x86_64, binary128 on arm64 and riscv64, `double` on i386 and PowerPC) in the direction of `fegetround`; run in a host test against values computed with MPFR |
| `strtoll` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:105`) |
| `strtoul` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:125`) |
| `strtoull` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/strto.c:92`) |
| `strtoumax` | inttypes.h | Base | supported | P | declared, defined in libc |
| `strxfrm` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1069`) |
| `strxfrm_l` | string.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1413`) |
| `swab` | unistd.h | XSI | supported | R | src/libc/xsi-crypto.c: swaps pairs, ignores a trailing odd byte and a non-positive count |
| `swprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (same printf core as `fwprintf`, so the width and the precision count characters; the result is the number of wide characters stored, or -1 when the buffer is too small) |
| `swscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc; reads through `vswscanf()`, so its limits hold (see there) |
| `sysconf` | unistd.h | Base | supported | H | `src/libc/sysconf.c:78`: handles all 113 names of the `sysconf` table of the standard (`_SC_PAGESIZE` is another name of `_SC_PAGE_SIZE`) and the extension `_SC_PHYS_PAGES`, the machine's physical memory in pages; a name outside the table sets `EINVAL`; an option that is not provided and a limit with no bound (`_SC_ATEXIT_MAX`, `_SC_CHILD_MAX`, `_SC_AIO_MAX`, `_SC_THREAD_THREADS_MAX`, ...) return -1 and leave `errno`. `_SC_ARG_MAX` is `ARG_MAX`, 262144, the byte budget that the argument and environment strings and their pointer tables of one `exec` share (a static assertion ties it to the kernel's value; more fails with `E2BIG`). The option values are those of the `_POSIX_*` macros, which `<unistd.h>` still defines as in [options](options.md); `_SC_ASYNCHRONOUS_IO` is `202405L`. Checked in a host test |
| `syslog` | syslog.h | XSI | supported | R | `src/libc/syslog.c:191`: `%m` is replaced by the text of `errno` as it was at the call (a `%` in that text is doubled; the expansion is in `src/libc/syslog-expand.c`); other behavior as `openlog()`. The expansion was checked in a host test; sending through the log socket was not run |
| `system` | stdlib.h | Base | supported | P | declared, defined in libc |
| `tan` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:97`) |
| `tanf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/trig.c:145`) |
| `tanh` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:176`) |
| `tanhf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/hyperbolic.c:406`) |
| `tanhl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1581`) |
| `tanl` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1468`) |
| `tcgetwinsize` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:55`) |
| `tcsetwinsize` | termios.h | Base | supported | P | declared, defined in libc (`src/libc/termios.c:121`) |
| `tdelete` | search.h | XSI | supported | H | same test as `tsearch()` |
| `telldir` | dirent.h | XSI | supported | R | same as `seekdir()` |
| `textdomain` | libintl.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:591`) |
| `tfind` | search.h | XSI | supported | H | same test as `tsearch()` |
| `tgamma` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/gamma.c:115`) |
| `tgammaf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/gamma.c:234`) |
| `tgammal` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/long-double.c:1710`) |
| `timespec_get` | time.h | Base | supported | P | declared, defined in libc |
| `timezone` | time.h | XSI | supported | R | set by `tzset()` |
| `tmpfile` | stdio.h | Base | supported | P | declared, defined in libc |
| `tmpnam` | stdio.h | Base | supported | P | declared, defined in libc |
| `tolower` | ctype.h | Base | supported | P | declared, defined in libc |
| `tolower_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1451`) |
| `toupper` | ctype.h | Base | supported | P | declared, defined in libc |
| `toupper_l` | ctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1442`) |
| `towctrans` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:532`) |
| `towctrans_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2180`) |
| `towlower` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:442`); in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff have no case partner; checked in a host test |
| `towlower_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1577`) |
| `towupper` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:464`); in the POSIX locale (`MB_CUR_MAX` 1) the values 0x80 to 0xff have no case partner; checked in a host test |
| `towupper_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1568`) |
| `trunc` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/rounding.c:32`) |
| `truncf` | math.h | Base | supported | P | declared, defined in libc (`src/libc/math/float.c:21`) |
| `truncl` | math.h | Base | supported | H | declared, defined in libc (`src/libc/math/long-double.c:984`): computes in the format of `long double` (x87 on x86_64, binary128 on arm64 and riscv64; on i386 and PowerPC it is `double`); run in a host test |
| `tsearch` | search.h | XSI | supported | H | src/libc/search.c: insert, duplicate, find, delete and in-order walk equal the reference |
| `ttyname` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4688`) |
| `ttyname_r` | unistd.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:4706`) |
| `twalk` | search.h | XSI | supported | H | same test as `tsearch()` |
| `tzname` | time.h | XSI | supported | R | set by `tzset()` |
| `tzset` | time.h | XSI | supported | R | src/libc/posix.c: parses a POSIX `TZ` string with the `Mm.w.d`, `Jn` and `n` rules and a US default rule; the 30 zones Settings offers, `Etc/UTC`, `Etc/GMT` and some old names are in a generated table (`src/libc/timezone-data.c`, written by `src/libc/timezone/gen-zones.py` from the text in `src/libc/timezone/zones/`, see [zone-data.md](zone-data.md)) that has each zone's changes of offset, daylight flag and name since 1970 and its rule from then on, so `TZ=Asia/Tokyo` and `TZ=:Asia/Tokyo` give the zone of that name and any other name is UTC; no file of a zone database is read, and before 1970 a zone has what it had at the start of 1970; when `TZ` is not set the zone is the name on the first line of `/etc/timezone` (UTC when the file is missing or holds a name the table does not know), looked at again at most once a second and at every `tzset()`, and `TZ=""` is UTC; checked in host tests (`tests/timezone-system-host-test.sh` against the host's own zones from 1970 to 2100, `tests/timezone-gen-host-test.sh` for the tool) |
| `ungetc` | stdio.h | Base | supported | P | declared, defined in libc (`src/libc/posix.c:6115`) |
| `ungetwc` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc |
| `unsetenv` | stdlib.h | Base | supported | P | declared, defined in libc (`src/libc/environment.c:233`) |
| `uselocale` | locale.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:463`); works without the thread library, where the locale of the single thread is one variable |
| `va_arg` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_copy` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_end` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `va_start` | stdarg.h | Base | supported | P | defined as a macro in the header |
| `vasprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vdprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vfprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vfscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:300`) |
| `vfwprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc (the wide format is converted to a byte format first, `src/libc/wide-extra.c`, and the printf core in `src/libc/format.c` then counts characters, not bytes: the width and the precision of `%s`, `%ls` and `%c` and the value `%n` stores are in characters, and the call returns the number of characters written, or `EOF` with `errno` set when a character has no multibyte form or the count does not fit an `int` (`EOVERFLOW`)) |
| `vfwscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc; src/libc/wide-extra.c, src/libc/scan.c: field widths, `%c` and `%n` count characters, not bytes (a UTF-8 character of several bytes is one; where `MB_CUR_MAX` is 1 a byte is a character); `%[` and `%l[` still match a set of bytes, so a multibyte character written in the set is compared byte by byte; UTF-8 is the only multibyte encoding the library has |
| `vprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:393`) |
| `vsnprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vsprintf` | stdarg.h, stdio.h | Base | partial | H | src/libc/format.c, run in a host test against exact expected values (every conversion of the families, the `L` length, 798 floating-point rows for each of `double` and the 53-, 64- and 113-bit-mantissa forms of `long double`): `%a` and `%A`, `L` with `f F e E g G a A`, `hh` and `h` truncation, `%n`, `%n$` and `*m$`, the `'` flag (grouping from `LC_NUMERIC`), `%C` and `%S`. The rounding direction is that of `fegetround`; `fesetround` currently accepts only `FE_TONEAREST` (the directed rounding macros are defined on x86_64, arm64, and riscv64, but `fesetround` refuses them), so the result is still rounded to nearest, ties to even. A text longer than `INT_MAX` bytes fails with `EOVERFLOW`. Still missing: the radix character is always `.` (a locale cannot change it); the 113-bit form (arm64 and riscv64) was run on the host only, not on those machines |
| `vsscanf` | stdarg.h, stdio.h | Base | supported | P | declared, defined in libc (`src/libc/scan.c:224`) |
| `vswprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc (same printf core as `fwprintf`, so the width and the precision count characters; the result is the number of wide characters stored, or -1 when the buffer is too small) |
| `vswscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc; src/libc/wide-extra.c, src/libc/scan.c: field widths, `%c` and `%n` count characters, not bytes (a UTF-8 character of several bytes is one; where `MB_CUR_MAX` is 1 a byte is a character); `%[` and `%l[` still match a set of bytes, so a multibyte character written in the set is compared byte by byte; UTF-8 is the only multibyte encoding the library has |
| `vwprintf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc (the wide format is converted to a byte format first, `src/libc/wide-extra.c`, and the printf core in `src/libc/format.c` then counts characters, not bytes: the width and the precision of `%s`, `%ls` and `%c` and the value `%n` stores are in characters, and the call returns the number of characters written, or `EOF` with `errno` set when a character has no multibyte form or the count does not fit an `int` (`EOVERFLOW`)) |
| `vwscanf` | stdarg.h, stdio.h, wchar.h | Base | supported | P | declared, defined in libc; reads through `vfwscanf()`, so its limits hold (see there) |
| `wcpcpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:352`) |
| `wcpncpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:372`) |
| `wcrtomb` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1198`). In the POSIX locale (`MB_CUR_MAX` 1) the values 0 to 0xff are 256 single-byte characters, and the wide character has the value of the byte; a UTF-8 locale has only ASCII as single-byte characters; a value above 0xff is `EILSEQ`; checked in a host test |
| `wcscasecmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:467`) |
| `wcscasecmp_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:482`) |
| `wcscat` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcschr` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:77`) |
| `wcscmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:34`) |
| `wcscoll` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcscoll_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1423`) |
| `wcscpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:55`) |
| `wcscspn` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsdup` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:411`) |
| `wcsftime` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcslcat` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:332`) |
| `wcslcpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:318`) |
| `wcslen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:25`) |
| `wcsncasecmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:435`) |
| `wcsncasecmp_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:501`) |
| `wcsncat` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsncmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:44`) |
| `wcsncpy` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:64`) |
| `wcsnlen` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide-extra.c:394`) |
| `wcsnrtombs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1670`) |
| `wcspbrk` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsrchr` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:88`) |
| `wcsrtombs` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1354`) |
| `wcsspn` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcsstr` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstod` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstof` | wchar.h | Base | supported | H | declared, defined in libc (`src/libc/wide-extra.c:121`): rounds the text once to `float`; run in a host test |
| `wcstoimax` | stddef.h, inttypes.h | Base | supported | P | declared, defined in libc |
| `wcstok` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstol` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstold` | wchar.h | Base | supported | H | declared, defined in libc (`src/libc/wide-extra.c:148`): the conversion of `strtold` on the characters of the wide string; run in a host test |
| `wcstoll` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstombs` | stdlib.h | Base | supported | P | declared, defined in libc |
| `wcstoul` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoull` | wchar.h | Base | supported | P | declared, defined in libc |
| `wcstoumax` | stddef.h, inttypes.h | Base | supported | P | declared, defined in libc |
| `wcswidth` | wchar.h | XSI | supported | R | src/libc/wide.c: sums `wcwidth()` |
| `wcsxfrm` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:129`) |
| `wcsxfrm_l` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1432`) |
| `wctob` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1292`). In the POSIX locale (`MB_CUR_MAX` 1) the values 0 to 0xff are 256 single-byte characters, and the wide character has the value of the byte; a UTF-8 locale has only ASCII as single-byte characters; checked in a host test |
| `wctomb` | stdlib.h | Base | supported | P | declared, defined in libc |
| `wctrans` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:522`) |
| `wctrans_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:2162`) |
| `wctype` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:486`) |
| `wctype_l` | wctype.h | Base | supported | P | declared, defined in libc (`src/libc/locale.c:1586`) |
| `wcwidth` | wchar.h | XSI | supported | R | src/libc/wide.c with the tables of src/libc/columns.h (Unicode 17.0.0): 0 for nonspacing and enclosing marks, default ignorable code points and Hangul vowel and trailing jamo (not U+00AD or U+115F), 2 for East Asian Wide and Fullwidth, -1 for controls, surrogates and U+2028 and U+2029; the environment variable `ZEDBSD_AMBIGUOUS_WIDE` widens ambiguous characters; in the POSIX locale (`MB_CUR_MAX` 1) a value of 0x80 to 0xff is not printable (-1) |
| `wmemchr` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemcmp` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:114`) |
| `wmemcpy` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemmove` | wchar.h | Base | supported | P | declared, defined in libc |
| `wmemset` | wchar.h | Base | supported | P | declared, defined in libc (`src/libc/wide.c:105`) |
| `wordexp` | wordexp.h | Base | supported | H | `src/libc/wordexp.c:141`: checks the text for the characters and expansions that the standard refuses (`WRDE_BADCHAR`, `WRDE_CMDSUB` with `WRDE_NOCMD`, `WRDE_SYNTAX`, `WRDE_BADVAL` with `WRDE_UNDEF`) and then runs `/bin/sh` as a child that expands the text, so the expansion is the shell's; the text is the shell's argument, never part of its script. `WRDE_APPEND`, `WRDE_DOOFFS`, `WRDE_REUSE` and `WRDE_SHOWERR` are handled. Limits: nesting of 128 levels; a `case` pattern `a)` inside `$( ... )` closes the command early in the check. Checked in a host test with the shell of the tree; the target run is not done |
| `wordfree` | wordexp.h | Base | supported | H | `src/libc/wordexp.c:206`: frees the words and resets `we_wordc` and `we_wordv`; keeps `errno` |
| `wprintf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc (the wide format is converted to a byte format first, `src/libc/wide-extra.c`, and the printf core in `src/libc/format.c` then counts characters, not bytes: the width and the precision of `%s`, `%ls` and `%c` and the value `%n` stores are in characters, and the call returns the number of characters written, or `EOF` with `errno` set when a character has no multibyte form or the count does not fit an `int` (`EOVERFLOW`)) |
| `wscanf` | stdio.h, wchar.h | Base | supported | P | declared, defined in libc; reads through `vfwscanf()`, so its limits hold (see there) |
| `y0` | math.h | XSI | supported | H | same test as `j0()`; zero gives -Inf, a negative argument gives NaN |
| `y1` | math.h | XSI | supported | H | same test as `j0()` |
| `yn` | math.h | XSI | supported | H | same test as `j0()` |

Summary of the 866 functions: 54 partial, 812 supported.

