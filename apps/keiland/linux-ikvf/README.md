# Keiland on Linux (`/dev/gpu0` / IKVF)

DRM/KMS を使わず、kernel module が出す `/dev/gpu0` の上で Keiland デスクトップを動かす Linux 版の build。zedBSD の表示・GPU backend と `libvulkan` をそのまま使い、入力・音・network などは既存の Linux 版の実装を使う。

## Build と install

repository の top から `make -f apps/keiland/linux-ikvf/Makefile`（または `make -C apps/keiland/linux-ikvf`）で build する。既定の build 先は `build/keiland-linux-ikvf`、既定の prefix は `/opt/keiland-ikvf`。

```sh
make -j4 -f apps/keiland/linux-ikvf/Makefile
```

既定の prefix を `/opt/keiland-ikvf` に分けてあるため、DRM/KMS 版（既定 `/opt/keiland`）と `lib/libvulkan.so.1` などが衝突せず並べて install できる。prefix は ELF の RUNPATH と compile 時の定数に埋め込まれるため、build と install の両方で同じ `KEILAND_PREFIX` を渡す。

```sh
make -j4 -f apps/keiland/linux-ikvf/Makefile KEILAND_PREFIX=/opt/keiland-ikvf
make -f apps/keiland/linux-ikvf/Makefile KEILAND_PREFIX=/opt/keiland-ikvf install DESTDIR="$PWD/build/tmp/stage"
```

主な変数:

| 変数 | 既定値 | 用途 |
| --- | --- | --- |
| `CC` | `cc` | 使用する C compiler |
| `AR` | `ar` | static library を作る archiver |
| `KEILAND_LINUX_BUILD` | `build/keiland-linux-ikvf` | build の出力先 |
| `KEILAND_PREFIX` | `/opt/keiland-ikvf` | install 先の prefix（RUNPATH にも入る） |
| `KEILAND_LINUX_OPT` | `-O2 -g` | 最適化・debug 情報などの compile option |
| `KEILAND_LINUX_EXTRA_CPPFLAGS` | 空 | 全 translation unit へ追加で渡す preprocessor option |
| `DESTDIR` | 空 | staging 用の root directory |

### RV64G・musl の cross build

共有 musl 用の cross compiler を `CC` で渡し、対象 kernel の `headers_install` で生成した header は musl の標準 header を隠さないよう `-idirafter` で渡す。static library 用の archiver は `AR` で指定する。`keiland-preview` の seccomp filter（`userland/desktop/preview/linux/confine.c`）は既定で x86_64 と arm64 だけを判別するため、RISC-V では `KEILAND_LINUX_EXTRA_CPPFLAGS` に `-DCONFINE_ARCH=AUDIT_ARCH_RISCV64` を渡す。

```sh
make -j4 -f apps/keiland/linux-ikvf/Makefile KEILAND_LINUX_BUILD=<dir> \
  CC="<OUT>/bin/mp1-linux-cc-shared -idirafter <OUT>/linux-headers/include" \
  AR=riscv64-linux-gnu-ar \
  KEILAND_LINUX_EXTRA_CPPFLAGS=-DCONFINE_ARCH=AUDIT_ARCH_RISCV64 all
```

`libvulkan.mk` は全 library・program の link に `-Wl,-z,stack-size=0x100000`（`PT_GNU_STACK` 1 MiB）を付与する。compositor と `libkeiland` の thread の多くが C library の既定 stack 大きさで動くため、musl の既定 128 KiB を zedBSD と同じ 1 MiB に引き上げている（glibc はこの flag を無視する）。

## 起動

`ikvf` と `ikvf_ghci` の 2 つの kernel module を読み込み、`/dev/gpu0` が存在する text console で、root として `KEILAND_SEAT=direct` を指定して起動する。

```sh
KEILAND_SEAT=direct /opt/keiland-ikvf/bin/keiland-desktop
```

## kernel に要る物

- `CONFIG_VT`（仮想端末の graphics mode 切り替えと keyboard の抑制）
- `CONFIG_INPUT_EVDEV`（`/dev/input/event*` からの入力）
- `CONFIG_PROC_FS`（process・system 情報の参照）
- `CONFIG_SECCOMP`（`keiland-preview` の閉じ込めを使う場合）
- kernel module 2 つ: `ikvf` と `ikvf_ghci`（`/dev/gpu0` を提供する基盤と GPU driver）

## 制限

- **logind の seat は無い**: `KEILAND_SEAT=direct` のみ対応する。`KEILAND_SEAT` 未指定でも `XDG_SESSION_TYPE=wayland` と `XDG_SESSION_ID` が設定された環境では logind が選ばれるが、起動を安全に止めるため `ENODEV` で失敗する（暗黙に `direct` へ落とさない）。
- **memory の保護の無い GPU は root のみ**: `/dev/gpu0` は root だけが扱える前提であり、`/dev/gpu0` の file descriptor や GPU buffer の handle を信頼しない process に渡さない。
- **`keiland-preview` の閉じ込め**: sandbox 機能を使うには kernel に `CONFIG_SECCOMP` が必要。
- **非 glibc 環境での `posix_spawn_file_actions_addclosefrom_np`**: glibc 以外の C library（musl など）では `posix_spawn_file_actions_t` に closefrom の項目を足せないため、呼び出し時点で親 process の descriptor に `CLOSE_RANGE_CLOEXEC` を掛ける。呼び出しの後に別の thread が `O_CLOEXEC` 無しで開いた descriptor は子 process に渡りうる。
- **権限エラーの案内**: root 以外で `/dev/gpu0` を開けない時の案内文は zedBSD 共通の表記のまま出る。
