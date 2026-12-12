# System variables (sysctl)

Status: specification

This is the list of the kernel's system variables: every name the kernel
answers through [`sysctl(2)`](../../userland/base/man/man2/sysctl.2) and
[`sysctlbyname(2)`](../../userland/base/man/man2/sysctlbyname.2), and the
names the [`sysctl(8)`](../../userland/base/sysctl/sysctl.8) command adds of
its own. [`sysctl(7)`](../../userland/base/man/man7/sysctl.7) describes each
variable in full; this page is the one table of all of them.

The kernel's table of names is in [`src/kern/sysctl.c`](../../src/kern/sysctl.c),
and the numbers and the structures it returns are in
[`include/uapi/sysctl.h`](../../include/uapi/sysctl.h). Where this page and
those files disagree, the files are right.

## How to read the tables

- **Name**: the dotted name that `sysctlbyname(2)` and `sysctl(8)` take.
- **MIB**: the numeric name that `sysctl(2)` takes, as the symbols of
  `include/uapi/sysctl.h` and their numbers, for example
  `{CTL_NET, NET_TCP, NET_TCP_ECN}` = `{4, 2, 11}`.
- **Type**: the C type of the value, or the structure it is.
- **Access**: whether the variable can only be read, or can also be written,
  and by whom.
- **Default**: the value after boot, where there is one.
- **Values**: the values a write accepts, where the variable can be written.
- **Meaning**: what the variable is and what a change does, in one sentence.
  A variable that exists only in a kernel built with a configuration option
  says so here.
- **Manual**: the manual page that describes the variable in full.

## hw

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
<!-- placeholder: one row per hw. name -->

## kern

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
<!-- placeholder: one row per kern. name -->

## net

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
<!-- placeholder: one row per net. name, with the range of values of each net.tcp switch -->

## vfs

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
<!-- placeholder: one row per vfs. name -->

## Names only sysctl(8) knows

These names are not kernel variables. The `sysctl(8)` command reads them from
elsewhere and shows them as if they were.

| Name | MIB | Type | Access | Default | Values | Meaning | Manual |
| --- | --- | --- | --- | --- | --- | --- | --- |
<!-- placeholder: vm.commit -->
