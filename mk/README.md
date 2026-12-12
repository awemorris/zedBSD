# mk/ build system guide

Status: current

この文書は zedBSD の build system を初めて読む人のための案内である。top の `Makefile` と `mk/` の下の
file が、それぞれ何のためにあるか、どの順に読まれるか、機種（platform）ごとに何が違うかを説明する。
設計の背景は [HAL and BSP Architecture](../docs/architecture/hal-and-bsp.md)、build の手順は
[build-from-source](../docs/howto/build-from-source.md) にある。

## 1. 全体像

build は「段（stage）」を順に作る流れである。段の名前は top の `Makefile` の target と同じ。

```
disk      ← vmunix  rootfs  firmware  bootloader
rootfs    ← vmunix  userland
vmunix    ← sysroot
userland  ← sysroot
sysroot   ← libc
libc      ← toolchain
bootloader ← firmware ← toolchain
```

（`A ← B` は「A を作る前に B を作る」。上から下へ読むと、`toolchain` → `libc` → `sysroot` → `vmunix`・`userland` →
`rootfs` → `disk` の流れになる。）

- `toolchain` は compiler（LLVM。GCC を使う機種の定義もある）を用意する。
- `libc` は C library・crt・compiler runtime を作り、`sysroot` はそれと header を `build/<機種>/sysroot` に集める。
- `vmunix` は kernel、`userland` は userland の package、`rootfs` は root の directory tree、
  `disk` は起動できる disk image（`hdd-image.img`）を作る。
- `firmware` は機種が要る firmware・device tree を取得し、`bootloader` は boot 用の file を作る。

仕事は 3 層に分かれている。

| 層 | 置き場所 | 役割 |
|---|---|---|
| top | `Makefile` | target の並びと、機種ごとの make を呼ぶ事だけ。 |
| 共通 | `mk/*.mk` | 機種に依らない定義: option、kernel の source 一覧、libc の source 一覧、rootfs の組み立て、userland の package 規則など。 |
| 機種 | `mk/platform-<機種>/` | 段ごとの file（`libc.mk`・`vmunix.mk` など）と、それらを順に読む `Makefile`。 |

top の `Makefile` は段の target を受けると、機種の `Makefile` を `make -f mk/platform-<機種>/Makefile <段>-platform`
（`userland` だけは `programs`）で別の make として呼ぶ。作業 directory はいつも repository の root なので、`mk/` の中の path は root からの path で書く。

## 2. top の `Makefile`

### 2.1 呼び方と変数

```sh
make PLATFORM=x86_64 toolchain-cached     # 作り済みの LLVM を取得して使う
make PLATFORM=x86_64 -j4 disk             # 全部作って disk image まで
make PLATFORM=rpi5 BUILD=build/try1 vmunix
```

| 変数 | 決まり方 |
|---|---|
| `CONFIGMK` | 既定は root の `config.mk`。`make CONFIGMK=別の file` で変えられる。top の `Makefile` はこれを `include` する。 |
| `PLATFORM` | 名前は `mk/platform-<名前>/` の `<名前>`。root の `config.mk` に既定（`x86_64`）があり、command line の `PLATFORM=` が優先する。空だと一覧を出して止まる（一覧は全機種ではない）。 |
| `ARCHITECTURE`・`BOARD`・`VARIANT` | root の `config.mk` の既定。top の `Makefile` は機種の `defaults.mk` を読まないので、top が表示する・使う値は config file か command line の値である（`cross-env` の triple もこの値で決まる）。機種の make の中では、`ARCHITECTURE`・`BOARD` は `defaults.mk` の `override` が優先する。 |
| `BUILD` | `build/$(PLATFORM)`。command line の `BUILD=` で変えられ、機種の make へは絶対 path で渡る。 |
| `VERSION`・`KERNEL_LTO`・`HOST_CC`・`HOST_CXX`・`PYTHON` | top の `Makefile` に既定があり、そのまま機種の make へ渡る。`KERNEL_LTO` は `full`・`thin`・`none`（`llvm.mk` が検査する）。 |

top の `Makefile` はさらに `ZEDBSD_BUILD_ID`（git の短い commit と日付）を作り、`vmunix` の段の前に
`$(BUILD)/gen/kern-build-id.h` を作って sysroot の header の位置へ写す（中身が変わった時だけ置き換える）。
`MAKEFLAGS += -r` と `.SUFFIXES:` で make の組み込み規則は使わない。

機種の make へ渡す変数（`EXPORT_LIST`）は `BUILD`（絶対）・`ZEDBSD_CONFIGMK`（`CONFIGMK` の絶対 path）・
`HOST_CC`・`HOST_CXX`・`PYTHON`・`VERSION`・`KERNEL_LTO`・`TOPLEVEL_BUILD` である。
command line で与えた変数（`PLATFORM=`・`CONFIG_X=y` など）は make の仕組みで機種の make にも届く。

### 2.2 target

| target | 前提 | 機種の make で走る target |
|---|---|---|
| `all`・`world` | `disk` | （`disk` と同じ） |
| `help` | なし | （top で表示。一部の target だけ載る） |
| `toolchain` | なし | `toolchain-platform` |
| `toolchain-cached` | なし | `toolchain-cached-platform`（作り済みの toolchain の取得） |
| `firmware` | `toolchain` | `firmware-platform` |
| `firmware-licenses`・`firmware-licenses-pending` | なし | `firmware-licenses-platform`・`firmware-licenses-pending-platform` |
| `bootloader` | `firmware` | `bootloader-platform` |
| `libc` | `toolchain` | `libc-platform` |
| `sysroot` | `libc` | `sysroot-platform` |
| `vmunix` | `sysroot` | `vmunix-platform` |
| `userland` | `sysroot` | `programs`（`mk/userland.mk`） |
| `rootfs` | `vmunix`・`userland` | `rootfs-platform` |
| `disk` | `vmunix`・`rootfs`・`firmware`・`bootloader` | `image-platform` |

`bootloader` が `firmware` を前提にするのは、機種によっては bootloader の file を firmware の cache から取り、
その cache を同時に 2 つの make が埋めないようにするためである。

`include` の順は、`config.mk`（`CONFIGMK`）→ 段の target → `mk/foreign.mk` → `mk/cross-env.mk`。
`foreign.mk` と `cross-env.mk` の target は 3.2 節に書く。

「どの段が何を作るか」「段の file が無い機種はどうなるか」は 4 章を見る。

## 3. `mk/*.mk`

| file | 役割 | 誰が読むか |
|---|---|---|
| `config.mk` | option の一覧と既定値 | 機種の `Makefile`、`userland.mk` |
| `test-config.mk` | test 用の option | `config.mk` の末尾 |
| `kernel.mk` | option に応じた kernel の source・define の一覧 | 機種の `vmunix.mk`（`mac68k` を除く）、`userland.mk` |
| `test-kernel.mk` | test・debug 用の kernel の define と source | `kernel.mk` の末尾 |
| `libc.mk` | libc・libm の source の一覧 | 機種の `libc.mk` |
| `userland.mk` | userland の package の選択と build の規則（`programs`） | 機種の `programs.mk` |
| `rootfs.mk` | root tree の組み立ての規則 | 機種の `rootfs.mk` |
| `tracking.mk` | object の作り直しの追跡 | 機種の `Makefile`（最後） |
| `toolchain.mk` | LLVM と GCC の定義を両方読み、取得の target を選ぶ | `platform-macppc32`・`platform-macppc64` の `Makefile` |
| `build-jobs.mk` | 入れ子の build 道具に許す job 数 | toolchain の mk、`platform-vf2/libc.mk`、`userland/packages/external.mk`、`userland/base/noct/Makefile` |
| `cross-env.mk` | 第三者の software を build する cross 環境 | top の `Makefile`、`userland.mk` |
| `foreign.mk` | host 向けの Keiland などの target | top の `Makefile` |
| `os-name.mk` | OS の名前の取り出し | どの make file も読まない |

### 3.1 option と kernel

**`config.mk`** は選べる項目（`CONFIG_*`）の一覧である。各項目は次の形で、すべて `?=` で既定値を置く
（`n` が多い）。節は Boot・Bus・Storage・Network・Graphics・Audio・Input・USB・Bluetooth・Thermal・Scheduling・
Camera・Smart Card・ACPI・I2C/SPI/GPIO・Debug・Tests・Userland Programs の順に並ぶ。

```make
# [NVMe driver]
#  - Description: Enable NVMe driver.
#  - Depends: CONFIG_DRIVER_PCI
CONFIG_DRIVER_PCI_NVME            ?= n
```

先頭に `PLATFORM`・`ARCHITECTURE`・`BOARD`・`VARIANT`（空の既定）があり、`CONFIG_USERLAND_PROGRAMS`
（入れる package の名前）・`CONFIG_USERLAND_STATIC`・`CONFIG_USERLAND_SINGLEBINARY` が末尾にある。
機種ごとの既定値は各機種の `defaults.mk` が置く（4 章）。

**`test-config.mk`** は kernel の試験機能の option（`CONFIG_KERNEL_TEST_CHECKPOINTS`・
`CONFIG_INPUT_TEST_INJECT` など）で、`config.mk` の「Tests」の節から `include` される。

**`kernel.mk`** は kernel の source の一覧を作る。流れは次のとおり。

1. `KERN_CPPFLAGS := -DKERN_VERSION=…` と、常に入る source の `KERN_SOURCES`（`src/kern/`・`src/drivers/generic/` の核）。
2. `KERN_MANPAGES`（device の manual page の名前）の初期値。
3. option ごとの節。`# [名前]` の注釈、`ifneq ($(filter y,$(CONFIG_X)),)` で囲み、
   `KERN_CPPFLAGS += -DCONFIG_X=1`・`KERN_SOURCES += …`・`KERN_MANPAGES += …` を並べる。
4. 最後に `CONFIG_KERN_SMALL_MEMORY`・`CONFIG_BUF_CACHE_KIB` の define と、`test-kernel.mk` の `include`。

`ZEDBSD_KERNEL_MK_INCLUDED` で二重 include を防ぐ。機種の `vmunix.mk` と `userland.mk`（`KERN_MANPAGES` を得る
ため）の両方が読むからである（`mac68k` の `vmunix.mk` は読まない）。
機種の `vmunix.mk` は、`kernel.mk` を読んだ後に `KERN_CPPFLAGS` を `:=` で作り直し、その中で
`$(KERN_CPPFLAGS)`（`kernel.mk` が作った分）を取り込む。

**`test-kernel.mk`** は test・debug 用の define と source を足す（PC/AT の serial mirror、RPi の serial console、
`test-config.mk` の各 option など）。`kernel.mk` が読む。

### 3.2 toolchain と build の補助

**`toolchain.mk`** は `toolchain-llvm/llvm.mk` と `toolchain-gcc/gcc.mk` を両方読み、`PLATFORM_TOOLCHAIN` が
`gcc` なら `toolchain-cached` を `toolchain-gcc-cached`、そうでなければ `toolchain-llvm-cached` にする。
現在これを読むのは `platform-macppc32` と `platform-macppc64` の `Makefile` で、他の機種は `llvm.mk` を直接読む。

**`build-jobs.mk`** は入れ子の build 道具（cmake など、自分で並列数を決める物）に許す job 数を 1 か所で決める。
`BUILD_JOBS` は、caller の `-j` の数があればそれ、無ければ machine の core 数か 16 の小さい方。
`BUILD_LINK_JOBS` は `BUILD_JOBS` の 8 分の 1（最低 1）で、大きな C++ の link 用である。
`make BUILD_JOBS=8 toolchain` のように caller が名指してもよい。

**`cross-env.mk`** は第三者の software を build する人のための入口である。`make cross-env` が sysroot の
後で `$(BUILD)/cross/` に次を書く。

| file | 内容 |
|---|---|
| `environment.sh` | `CC`・`CXX`・`AR`・`PKG_CONFIG` などを設定する file |
| `bin/zedbsd-*` | target・sysroot・link の約束を足す compiler・tool の wrapper |
| `zedbsd.cmake`（と `zedbsd.cache`） | CMake の toolchain file |
| `meson-cross.ini`（と `meson-native.ini`） | Meson の cross file |
| `lib/` | program が link する shared library（`libc.so` と、architecture によっては `libutil.so`） |

wrapper は `mk/tools/gen-cross-toolchain.sh`、Meson の file は `mk/tools/gen-meson-cross.sh` が作る。
target triple は `ARCHITECTURE` から決まる（`x86_64-unknown-zedbsd`・`i386-unknown-zedbsd`・
`aarch64-unknown-zedbsd`・`riscv64-unknown-zedbsd`・`armv7-unknown-zedbsd-eabihf`）。
`userland.mk` もこの file を読み、`userland/packages/` の外部 package が同じ cross 環境を使う。

**`foreign.mk`** は zedBSD の機種の build ではなく、host 側の target を持つ:
`keiland-linux`・`keiland-linux-install`・`keiland-freebsd`・`keiland-freebsd-install`（Keiland desktop を
Linux・FreeBSD の host に build し、install する。host の package が足りなければ
`mk/tools/keiland-prerequisites.sh` が確かめる）と、Windows 向けの `browser-win32`・`terminal-win32`。

**`os-name.mk`** は `include/kern/os-name.h` から `OS_NAME` と `OS_ID` を取り出す作りで、取り出せなければ `$(error)` で止まる。
いまは読む make file が無く、`OS_NAME` の `sed` が探す macro 名（`ZEDBSDOS_NAME`）は header の `ZEDBSD_OS_NAME` と合っていない。

### 3.3 libc・userland・rootfs・追跡

**`libc.mk`** は libc の source の一覧（`LIBC_SOURCES`）と libm の一覧（`LIBM_SOURCES`・`LIBM_HEADERS`）を持つ。
compile の規則と flag、crt の規則は機種の `libc.mk` が持つ。
compiler runtime の source は LLVM の source tree から取るので、その展開を待つ規則もここにある。

**`userland.mk`** は userland の package（1 つの directory と Makefile）を選んで作る。

- 設定を読む順は `config.mk` → 機種の `defaults.mk` → `ZEDBSD_CONFIGMK`。`CONFIG_USERLAND_PROGRAMS`
  には、`sh init cron getty syslogd networkd mount fsck sysctl net ifconfig route dhcpc` が必ず足される。
  `CONFIG_USERLAND_SINGLEBINARY` を指定すると、その package と `crunch` も選ばれる。
- package の探索: `userland/firmware/*/`・`userland/base/*/` と `*/*/`・`userland/desktop/*/` と `*/*/`・
  `userland/packages/*/`・`userland/x11/*/`・`userland/tests/*/` の `Makefile`（`build-*` を除く）。
  directory の名前が選ぶ名前で、`NAME` を選ぶと `NAME-firmware`・`NAME-test` の directory も選ばれる
  （`pkg_aliases`）。
- 規則: package ごとに `$(BUILD)/packages/<名前>/.stamp` を作り、`make -C <directory>` で子の make を走らせる。
  外部 package（`userland/packages/`）には外部 package 用の変数、他には機種の `USER_CFLAGS` などを渡す。
  `programs` が選ばれた package の stamp をまとめる。
- package 間の依存（先に作る library など）は、この file の下の方に stamp 同士の規則として並べてある。
- `firmware-licenses` は選ばれた firmware package の license 確認（`yes | make firmware-licenses`）を順に走らせる。
- 設定の stamp（`$(BUILD)/.package-config`）が変わると、全 package の make を走らせ直す。

package の側の書き方は `userland/base/package.mk`（`PROG`・`SRCS` など）にある。

**`rootfs.mk`** は root tree（`$(BUILD)/rootfs/`）の組み立てを定義する。

- directory の一覧、account・設定・service の file とその mode の一覧（`ROOTFS_*`）。
- 規則を作る macro `ROOTFS_TREE_RULE`（引数: architecture の id・入力の一覧・`--file`/`--mode` の一覧）。
  tree は次の順で作る。(1) 空の directory と `lib/arch.id`・`etc/zedbsd-root`。(2) package が `$(BUILD)` に
  install した物（`bin`・`sbin`・`usr/*`・`dynamic`・`lib/firmware`・`share`・`etc`）。(3) `--file`・`--subtree`・
  `--mode` の一覧（設定の stamp、機種の一覧、package の一覧と record、`ROOTFS_EXTRA_FILES` の順。
  `--file` と `--subtree` を先に、`--mode` を後に処理する）。(4) symbolic link
  （`ROOTFS_PACKAGE_LINKS` と package の record）。(5) 開発用の header・library（`CONFIG_ROOTFS_DEVELOPMENT`
  が `y` の時は sysroot から写し、`n` の時は取り除く）。
- 設定が変わった時だけ tree を作り直すための stamp（`$(BUILD)/.rootfs-config`）。

**`tracking.mk`** は作り直しの追跡を足す。機種の `Makefile` の最後に読む（機種の file が定義する object の
一覧と flag を参照するため）。

- kernel の object は flag の stamp（`$(BUILD)/.kernel-flags`）と、compiler が書く header の依存（`-MMD -MP`）に従う。
- libc の object も同じ（`$(BUILD)/.libc-flags`）。
- package の stamp は sysroot の完成（`SYSROOT_COMPLETE_STAMP`）を order-only の前提にする。

## 4. `mk/platform-*/`

### 4.1 機種の `Makefile` と段の file

機種の `Makefile` は、`make -f mk/platform-<機種>/Makefile` で top から呼ばれる。構造は 11 機種でほぼ同じで、
`platform-x86_64/Makefile` が基準である。

```make
include mk/config.mk                         # 選べる項目の既定（?=）
include mk/platform-x86_64/defaults.mk       # 機種の既定（:=）
include $(ZEDBSD_CONFIGMK)                   # 利用者の設定

include mk/toolchain-llvm/llvm.mk            # compiler の定義
toolchain-platform: toolchain-llvm
toolchain-cached-platform: toolchain-llvm-cached

include mk/platform-x86_64/libc.mk           # 段の file
include mk/platform-x86_64/sysroot.mk
include mk/platform-x86_64/vmunix.mk
include mk/platform-x86_64/firmware.mk
include mk/platform-x86_64/bootloader.mk
include mk/platform-x86_64/programs.mk
include mk/platform-x86_64/rootfs.mk
include mk/platform-x86_64/image.mk

include mk/tracking.mk                       # 最後
```

設定の優先順位（後ろほど強い）は次のとおり。`mk/config.mk`（`?=`）→ 機種の `defaults.mk`（`:=`、
`ARCHITECTURE`・`BOARD` は `override`）→ `ZEDBSD_CONFIGMK`（利用者の file）→ command line。
したがって `defaults.mk` は、`mk/config.mk` の各 option の機種ごとの既定値を決める場所である。

各段の file の役割（`platform-x86_64` の例。名前は `<段>-platform` の target に対応する）:

| file | 役割 | 主な target・成果物 |
|---|---|---|
| `defaults.mk` | `ARCHITECTURE`・`BOARD`、`CONFIG_*` の既定、`CONFIG_USERLAND_PROGRAMS +=` で入れる package の一覧 | （変数だけ） |
| `libc.mk` | `mk/libc.mk` を読み、機種の flag（`<ARCH>_LIBC_STATIC_CFLAGS`・`…_DYNAMIC_CFLAGS`）と規則を置く | `libc-platform`。`$(BUILD)/libc/` に `libc.a`・`libc.so`・`libm.a`（空の archive）・`libutil.a`/`.so`・`ld.so`（`src/rtld`）・`libc.o`・`crt0.o`・`crt1.o`・`libzedbsd-compiler-rt.a`/`.o`・`libclang_rt.builtins.a` |
| `sysroot.mk` | public header（`include/libc`・`include/uapi`・`userland/desktop/include`）を `$(BUILD)/sysroot/usr/include` に、library・crt・linker script（`user.ld`・`vmunix.ld`）を `usr/lib` 以下に写し、shared library は `$(BUILD)/dynamic/` にも置く。最後に小さな program を link して確かめる | `sysroot-platform`、stamp `$(BUILD)/sysroot/.zedbsd-sysroot-complete` |
| `vmunix.mk` | `mk/kernel.mk` を読み（`mac68k` を除く）、`KERN_CPPFLAGS`・`KERN_CFLAGS`、HAL と機種の kernel の source（`KERN_SOURCES`・`KERN_ASM`）、object の一覧 `VMUNIX_OBJS`、link の規則を置く | `vmunix-platform`、`$(BUILD)/vmunix`。link の後に未解決の symbol が無い事を確かめる |
| `firmware.mk` | firmware・device tree の取得（無い機種は空の target） | `firmware-platform`・`firmware-licenses-platform` |
| `bootloader.mk` | boot 用の file の build（無い機種は空の target） | `bootloader-platform` |
| `programs.mk` | `mk/userland.mk` を読み、package の make に渡す `USER_CPPFLAGS`・`USER_CFLAGS` を置く | `programs`（`userland.mk` が定義） |
| `rootfs.mk` | `mk/rootfs.mk` を読み、`ROOTFS_TREE_RULE` を機種の id で呼ぶ | `rootfs-platform`（`$(BUILD)/rootfs/.stamp`） |
| `image.mk` | 部品を集めて disk image を作る（4.3 節） | `image-platform`、`$(BUILD)/hdd-image.img` |
| `Makefile` | 上の file を読む順を決める | `toolchain-platform`・`toolchain-cached-platform` |
| `vmunix.ld`・`user.ld` | kernel と user program の linker script（`user.ld` は sysroot に入る） | |
| `zedbsd.cfg` | boot 時の設定（`kernel=`・`rootpart=`・`swap0=` など）の元。x86・PC-98 の `image.mk` は config の option に応じて行を足してから image に入れる | |

`firmware-licenses-platform` は、firmware が要らない機種でも `mk/userland.mk` の `firmware-licenses` を呼び、
選ばれた firmware package の license 確認を行う。

### 4.2 機種の違い

| 機種 | `ARCHITECTURE` / `BOARD` | boot | image |
|---|---|---|---|
| `x86_64` | x86_64 / pcat | UEFI（`BOOTX64.EFI`）、BIOS（stage1・`stage2-chain`・`partition-pbr`・`BOOTZBSD.EXE`）、両対応（hybrid）。`VARIANT`（既定 `uefi`）で選ぶ | `make-x86-hdd-image.py`。FAT の boot partition・UFS の root・swap |
| `i386` | i386 / pcat | BIOS の段を `bootloader-platform` が作る（`BOOTX32.EFI` の規則もある）。image は BIOS（`image.mk` が `--variant bios` を渡す） | `make-x86-hdd-image.py` |
| `intelmid64` | x86_64 / pcat | UEFI（edk2-intel-mid）。x86_64 の段の file をそのまま使う | x86_64 と同じ |
| `pc9821`・`pc9801ns` | i386 / pc98 | PC-98 の loader の段: stage1（IPL）・stage2（LBA2 loader）・`partition-pbr`・`BOOTZBSD.EXE`。kernel は link 後に `patch-stage2.py` で header を直す | `make-pc98-hdd-image.py`（head の数: `pc9821` は 8、`pc9801ns` は 4） |
| `rpi4` | arm64 / rpi4 | Raspberry Pi の firmware（`start4.elf` など）が SD card の FAT の partition から kernel（flat binary の `vmunix`）を読む。`config.txt`・`cmdline.txt`・device tree を作る | `make-rpi4-ufs-root-hdd-image.py`（`make-rpi4-hdd-image.py` で MBR/FAT32 の boot partition を作り、UFS の root と swap を足す） |
| `rpi5` | arm64 / rpi5 | EEPROM の bootloader が FAT から `config.txt`・kernel・device tree を読む | `rpi4` と同じ tool |
| `vf2` | riscv64 / vf2 | vendor U-Boot が EFI system partition から `BOOTRISCV64.EFI` を読み込む。`boot.scr`・`uEnv.txt`・device tree も置く | `platform-vf2/tools/make-vf2-hdd-image.py` |
| `macppc32` | ppc32 / mac99 | Open Firmware が HFS の boot partition の CHRP script（`\ppc\bootinfo.txt`）から kernel（`\vmunix`）を起動する。loader は作らない | `make-macppc32-image.py`（Apple partition map・HFS・UFS・swap） |
| `macppc64` | ppc64 / macppc64 | `macppc32` と同じ形。Open Firmware には 32 bit の ELF container（`vmunix.elf32`）を渡す | `make-macppc32-image.py` |
| `mac68k` | m68k / mac68k | ROM が disk の driver 経由で boot block を読み、第 2 段 `zedboot` が kernel を読む（`bootloader/mac68k/`） | `make-mac68k-image.py`（Apple partition map・HFS・UFS・swap）。disk の driver は含まず、Apple の tool が入れる物を使う |

段の file の揃い方:

- `intelmid64`: `defaults.mk`・`Makefile`・`vmunix.ld` だけを持つ。`defaults.mk` は x86_64 の既定を読み、
  desktop の GPU driver と firmware を外し、PowerVR の driver と firmware package を足す。
  `Makefile` は x86_64 の段の file を読む（`vmunix.mk` は `$(PLATFORM)` の `vmunix.ld` を使うので、
  この機種の linker script が使われる）。
- `mac68k`: `libc.mk`・`sysroot.mk`・`programs.mk`・`rootfs.mk`・`user.ld` を持たない。`image.mk` の注釈どおり、
  `make … disk` ではなく `image-platform` を直接走らせる。kernel は libc でなく `include/libc` の header を使い、
  `vmunix.mk` は `mk/kernel.mk` を読まずに HAL と機種の source だけを並べる。
  `defaults.mk` は `PLATFORM_TOOLCHAIN := gcc` を置くが、`Makefile` が読むのは `llvm.mk`（`gcc.mk` ではない）。
- `macppc64`: `zedbsd.cfg` を持たない。`libc.mk` は `mk/libc.mk` を読まない。
- `macppc32`: `zedbsd.cfg` があるが、`image.mk` はこれを使わない。
- `rpi4`・`rpi5`・`vf2`: `firmware.mk` が firmware・device tree を取得する。cache への取得で size と SHA-256 を確かめ、
  license の確認（`userland/firmware/zedbsd-firmware.mk` の仕組み）を行う。
- 機種ごとの追加の file: `rpi4`・`rpi5` の `config.txt` と `*-boot-firmware.notice`、`rpi4/tools/make-rpi4-config.py`、
  `vf2` の `boot.cmd`・`uEnv.txt`・`dtb.LICENSE`・`config.txt`・`tools/`、`x86_64/bootcfg/`（`zedbsd.cfg` の例 3 つ）、
  `pc9801ns/README.md`（機種の注意）。

### 4.3 `image.mk` の共通の形

x86_64・i386・pc98・rpi4・rpi5・vf2 の `image.mk` は同じ形の部品を持つ（機種により細部は違う）。

1. host の image tool: `mk/tools/zedimage-host.c` を `$(HOST_CC)` で build（`$(BUILD)/zedimage-host`）。
   root の UFS image を書く時の本体になる。
2. root の UFS image: `mk/tools/make-rootfs.py` が `$(BUILD)/rootfs/` から作る（`--profile` は機種の architecture）。
3. swap image: `mk/tools/make-swapfile.py`。
4. boot の設定の file: x86・PC-98 は `zedbsd.cfg` の元に、`CONFIG_BOOT_SPLASH`・`CONFIG_GRAPHICAL_LOGIN`・
   `CONFIG_QUIET_BOOT` に応じた行（`logo=`・`login=graphical`・`kmsg=quiet`）を足す。rpi4・rpi5 は
   `bootloader.mk` が `cmdline.txt` と `config.txt` を作り、vf2 は `zedbsd.cfg` を作る。設定が変わった時だけ置き換える。
5. disk image 本体 `$(BUILD)/hdd-image.img`: 機種の image tool に kernel・bootloader・上の image を渡す。
   寸法は `ROOT_MIB`・`SWAP_MIB` などの変数で変えられる。
6. `check-disk-image`: `mk/tools/check-*-image.py` で image を検査する（多くの機種にある）。

## 5. toolchain と `mk/tools/`

### 5.1 `mk/toolchain-llvm/`

project の LLVM（clang・lld・llvm-ar など）の取得と build を定義する。

| file | 内容 |
|---|---|
| `llvm.mk` | `ARCHITECTURE` から target triple、`CC`・`LD`・`AR` などと `CFLAGS`（`--target`・`--sysroot`）を決める。target: `toolchain-llvm`（source から build して `build/llvm/` に install）、`toolchain-llvm-cached`（作り済みの archive を取得し、SHA-256 を確かめて展開）、`llvm-download`、`llvm-source` |
| `version.mk` | version・source archive の URL と SHA-256・patch の水準・cache の archive の名前と SHA-256 |
| `patches/` | LLVM の source に当てる patch（名前の順） |
| `Makefile` | 単独で `make -C mk/toolchain-llvm` を使う入口（`KERNEL_LTO` は呼ぶ側が与える） |

展開した source は、archive と patch の hash を `.patched` に記録して判定し、一致する時はそのまま使う。
LLVM の install 先（`build/llvm/`）・source（`build/llvm-source/`）・作業 directory（`build/llvm-build/`）は、
`BUILD` ではなく repository の `build/` の直下にあり、機種で共有する。
`KERNEL_LTO` の値から `KERNEL_LTO_CFLAGS` を作るが、現在の機種の `vmunix.mk` はこれを使っていない。

### 5.2 `mk/toolchain-gcc/`

LLVM が受け持たない architecture 用の GNU toolchain を、GNU の release の tarball から作る。target は
`m68k-elf`（freestanding、C のみ、libc は作らない）、`build/gcc/` に install する。

| file | 内容 |
|---|---|
| `gcc.mk` | `PLATFORM_TOOLCHAIN := gcc` の機種のための compiler の定義、`toolchain-gcc`（binutils と GCC の build）、`toolchain-gcc-cached`（作り済みの archive の取得）、`toolchain-gcc-cache-archive`（その archive を作る）、`gcc-download` |
| `version.mk` | binutils・GCC・GMP・MPFR・MPC の archive の URL と SHA-256、cache の archive の名前と SHA-256 |
| `patches/` | GCC に当てる patch（freestanding target の C の型を zedBSD の他の 32 bit port に揃える） |
| `Makefile` | 単独の入口。読む path は `mk/gcc/gcc.mk` と書かれていて、この tree にその path は無い |

`gcc.mk` を読む make file は、いまは `mk/toolchain.mk`（`platform-macppc32`・`platform-macppc64` が読む）だけである。

### 5.3 `mk/tools/`

make から呼ばれる host 側の script と C の tool。目的で分けると次のとおり。主な呼び元の機種を括弧に書く。

**disk image を作る**

| tool | 内容 |
|---|---|
| `make-x86-hdd-image.py` | x86 の disk（BIOS・UEFI・hybrid）（x86_64・i386） |
| `make-pc98-hdd-image.py` | PC-98 の disk（pc9821・pc9801ns） |
| `make-rpi4-hdd-image.py`・`make-rpi4-ufs-root-hdd-image.py` | Raspberry Pi 4・5 の MBR/FAT32 の SD image と、それへの UFS の root・swap の追加 |
| `make-mac68k-image.py`・`make-macppc32-image.py` | Apple partition map の disk（mac68k・macppc32・macppc64） |
| `make-rootfs.py`・`zedimage-host.c`・`zedimage.py`・`ufs_format.py` | root tree から UFS image を作る。`zedimage-host.c` が image を書く C の本体、`zedimage.py` がそれを呼ぶ補助、`ufs_format.py` は Python の UFS の writer |
| `make-swapfile.py`・`make-data-image.py`・`overlay_journal_format.py` | swap の file、overlay が書く data image とその journal の初期形 |
| `hfs.py`・`apm.py`・`apm-driver-dump.py` | HFS の volume、Apple partition map、Apple の disk から driver を取り出す開発用の補助 |
| `make-boot-splash.py` | 起動時に loader が描く画像 |

**boot 部品の仕上げ**

| tool | 内容 |
|---|---|
| `finalize-bios-stage2.py` | BIOS の第 2 段の size・checksum の header を仕上げる |
| `finalize-mac68k-stage2.py` | mac68k の第 2 段と relocation を仕上げる |
| `patch-stage2.py` | PC-98 の kernel の ELF を検査し、header を書き換える |
| `make-mz-exe.py` | real mode の image を DOS の MZ 実行形式で包む（`BOOTZBSD.EXE`） |

**検査**

| tool | 内容 |
|---|---|
| `check-x86-hdd-image.py`・`check-pc98-hdd-image.py`・`check-rpi4-hdd-image.py`・`check-mac68k-image.py` | 各 disk image の検査（各 `image.mk` の `check-disk-image`） |
| `check-ufs-image.py` | UFS image の検査 |
| `check-arm64-vmunix.py` | arm64 の kernel の ELF と image の検査（rpi4・rpi5） |
| `check-dynamic-elf.py` | `ld.so` が扱えない dynamic ELF の機能を拒む（外部 package が使う） |

**cross 環境と package の補助**

| tool | 内容 |
|---|---|
| `gen-cross-toolchain.sh`・`gen-meson-cross.sh` | `cross-env.mk` が呼ぶ。compiler の wrapper・CMake・Meson の file を作る |
| `keiland-prerequisites.sh` | `foreign.mk` が呼ぶ。host の package を確かめる |
| `gen-removed-files.py` | package の record から、`sysinst prune-moved` が使う「移動した file の一覧」を作る |
| `installer-manifest.py`・`installer-units.py`・`installer-live.py`・`installer-root-size.py` | installer の image を単位に切る・組み立てる |
| `tr.py` | Keiland の翻訳 catalog |

**その他**

| tool | 内容 |
|---|---|
| `zedbuild.py` | 上の script が共有する補助 |
| `menuconfig.py` | curses の設定 menu。option の一覧を `config/` の下から読む作りだが、この tree に `config/` は無く、書き出す変数名も現在の `mk/` が読む物と違う |
| `release/` | release 用の道具: nightly の package（`zedbsd-nightly.mk` は単独で使い、top の `Makefile` は読まない）、license の目録（`license-inventory.py`・`license-components.json`）、R2 への upload（`r2.py`）、tag の検査（`release-tag.py`） |

機種の directory の中の `tools/`: `platform-rpi4/tools/make-rpi4-config.py`（`config.txt` を option に合わせて作る）、
`platform-vf2/tools/`（`make-vf2-hdd-image.py`・`check-vf2-hdd-image.py`・`make-bootriscv64.py`・
`check-bootriscv64.py`・`make-uboot-script.py`）。

## 6. option や file を足す

規則は次のとおり。

- **top の `Makefile` は target の並びと include の順だけを書く。** 中身は `mk/` に置く。共通の物は
  `mk/<主題>.mk`、機種の物は `mk/platform-<機種>/<段>.mk`。
- **名前を揃える。** `CONFIG_*` の名前は `mk/config.mk`・`defaults.mk`・`mk/kernel.mk`・source の `#if` の
  4 か所で同じにする。
- **読む順を守る。** ある変数を使う規則は、その変数を定義する mk より後に読む。機種の `vmunix.mk` は
  `KERN_CPPFLAGS` と `KERN_CFLAGS` を `:=` で作り直すので、共通の側から足す flag は、その後に `+=` する。
- `ifeq`・`ifneq`・`ifdef`・`ifndef` の block には、何を決めるかの comment を付け、block の間は空行で分ける。
- 子の make は別の directory で走るので、path は repository の root から書く（`$(REPO_ROOT)/…`）。
- 設定の値で中身が変わる file は、毎回作って、変わった時だけ `cmp -s` の後に `mv` で置き換える。

### 6.1 新しい option

1. `mk/config.mk` に、`# [名前]`・`#  - Description:`（と、あれば `#  - Depends:`）の注釈を付けて、
   `CONFIG_NAME ?= n` を適切な節に置く。
2. kernel の option は `mk/kernel.mk` に `# [名前]` の節を足す。

   ```make
   # [Example driver]
   ifneq ($(filter y,$(CONFIG_DRIVER_EXAMPLE)),)
   KERN_CPPFLAGS += -DCONFIG_DRIVER_EXAMPLE=1
   KERN_SOURCES += \
   	src/drivers/example/example.c
   KERN_MANPAGES += example
   endif
   ```

3. 機種が既定で有効にするなら、その機種の `defaults.mk` に `CONFIG_DRIVER_EXAMPLE := y` を足す。
4. source 側の `#if` の名前を同じにする。
5. test 専用の option は `mk/test-config.mk` と `mk/test-kernel.mk` に置く。

### 6.2 新しい source・package

- kernel の source: option に属するなら `kernel.mk` のその節の `KERN_SOURCES`、機種に属する HAL・driver なら
  その機種の `vmunix.mk`、常に要るなら `kernel.mk` の先頭の一覧。
- libc の source: `mk/libc.mk` の `LIBC_SOURCES`（または `LIBM_SOURCES`）。これを読む機種の libc に入る。
- userland の package: `userland/<group>/<名前>/` に、`package.mk` を読む `Makefile` を置き、機種の `defaults.mk`
  （か利用者の設定）の `CONFIG_USERLAND_PROGRAMS` に名前を足す。1 つの package が複数の program・library を
  作ってよい。別の package の library が先に要るなら、`mk/userland.mk` に stamp 同士の規則を足す。
- 作り直しの追跡が要る新しい object の群は、`mk/tracking.mk` にも足す。

### 6.3 新しい機種

近い機種の directory を元にして、`mk/platform-<名前>/` に 4.1 節の段の file と `Makefile` を作る。
`Makefile` の include の順（`config.mk` → `defaults.mk` → `ZEDBSD_CONFIGMK` → toolchain → 段 → `tracking.mk`）と、
`<段>-platform` の target 名を守れば、top の `Makefile` は変えずに `make PLATFORM=<名前> …` で使える。
`PLATFORM` が空の時に出す一覧は top の `Makefile` にあるので、必要なら足す。

### 6.4 変えた後の確かめ

- `make -n` で、走る command が意図どおりかを見る。ただし `toolchain-llvm/llvm.mk` の clang の規則は 1 行の中に
  `$(MAKE)` を含むので、`-n` でも走る（`make llvm-source` と `mkdir`、cmake の設定が実行され、`build/llvm-build/` ができる）。
  `toolchain` を含む target の dry run には注意する。
- `make -p` で、変数が意図どおりに展開されているかを見る。
- 何も変えずに 2 回目を流して、作り直しが無い事を見る。
- header（か flag）を 1 つ変えて、それに依る object だけが作り直される事を見る。

target の並び・include の順・変数の仕組み・既定値の決め方といった枠組みを変える場合や、既存の既定値・意味を変える
場合は、差分の案を示して review を受けてから当てる。file や option を足すだけなら、上の規則に従って直接足してよい。
