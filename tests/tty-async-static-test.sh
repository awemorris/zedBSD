#!/bin/sh
# Static check of how terminals and pseudo terminals tell the registry of
# asynchronous notification (O_ASYNC) that they became readable, which tty.c
# has no host harness for: the object each kind of terminal file follows, and
# the input and output paths that name it.
#
#   sh tests/tty-async-static-test.sh [ROOT]
#
# Environment: TTY_C, TTY_H, CONSOLE_DEVICE_C, CDEV_C and CDEV_H name copies of
# src/kern/tty/tty.c, include/kern/tty.h, src/kern/tty/console-device.c,
# src/kern/dev/cdev.c and include/kern/cdev.h to check (the mutation check uses them).  A failed
# check prints a line starting with "FAIL:"; the last line is
# `tty-async-static-test: PASS` or `FAIL`.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=${1:-$(cd "$(dirname -- "$0")/.." && pwd)}
TTY_C=${TTY_C:-$ROOT/src/kern/tty/tty.c}
TTY_H=${TTY_H:-$ROOT/include/kern/tty.h}
CONSOLE_DEVICE_C=${CONSOLE_DEVICE_C:-$ROOT/src/kern/tty/console-device.c}
CDEV_C=${CDEV_C:-$ROOT/src/kern/dev/cdev.c}
CDEV_H=${CDEV_H:-$ROOT/include/kern/cdev.h}
export TTY_C TTY_H CONSOLE_DEVICE_C CDEV_C CDEV_H
exec /usr/bin/python3 -I - <<'PY'
import os
import sys

failed = 0


def check(ok, what):
    global failed
    if not ok:
        print("FAIL: " + what)
        failed = 1


def read(name):
    return open(os.environ[name]).read()


def function_body(text, name):
    """The text of the function defined as `name(` at the start of a line."""
    begin = text.index("\n" + name + "(\n")
    return text[begin:text.index("\n}\n", begin)]


def before(body, first, second):
    """True when both are in the body and the first comes before the second."""
    a = body.find(first)
    b = body.find(second)
    return 0 <= a < b


tty_c = read("TTY_C")

# Input paths: after the byte is queued and the lock is given up, the terminal is named.
feed = function_body(tty_c, "tty_input_feed")
check(before(feed, "if (result.notify) {\n\t\tpoll_notify();\n\t\tfile_async_notify(tty);",
              "tty_output_send(tty, NULL, result.echo"),
      "tty_input_feed names the terminal when the byte made input readable, before the echo")
check(before(feed, "spin_unlock_irqrestore(&tty->lock, irq);\n\n\t/*\n\t * Tells the end",
              "file_async_notify(tty);"),
      "tty_input_feed names the terminal after the terminal's lock is given up")
event = function_body(tty_c, "tty_console_input_event")
check(before(event, "spin_unlock_irqrestore(&tty->lock, irq);\n\t\tif (accepted) {",
             "file_async_notify(tty);"),
      "tty_console_input_event names the terminal after a key sequence was queued")
pty_byte = function_body(tty_c, "pty_input_byte")
check(before(pty_byte, "spin_unlock_irqrestore(&tty->lock, irq);", "file_async_notify(tty);"),
      "pty_input_byte names the slave's terminal after its lock is given up")
output = function_body(tty_c, "pty_output_bytes")
check(before(output, "pair->output_used++;", "file_async_notify(pair);"),
      "pty_output_bytes names the pair when slave output was queued for the master")

# A hangup is a change a follower of the terminal is told of, with no lock held;
# the close of the last slave is one for the master.
hangup = function_body(tty_c, "tty_hangup")
check(before(hangup, "spin_unlock_irqrestore(&tty->lock, irq);", "file_async_notify(tty);") and
      before(hangup, "file_async_notify(tty);", "process_controlling_tty_detach_session("),
      "tty_hangup names the terminal after its lock is given up")
slave_close = function_body(tty_c, "pty_slave_close")
check(before(slave_close, "spin_unlock_irqrestore(&pair->lock, irq);", "file_async_notify(pair);") and
      before(slave_close, "file_async_notify(pair);", "pair->active = 0;"),
      "pty_slave_close names the pair for the master, after the pair's lock is given up and before the pair is made inactive")

# The objects the files follow.
check("return &handle->pair->slave;" in function_body(tty_c, "pty_slave_async_key"),
      "a pty slave follows its terminal")
check("return handle->pair;" in function_body(tty_c, "pty_master_async_key"),
      "a pty master follows its pair")
check("return &handle->tp->tty;" in function_body(tty_c, "tty_port_async_key"),
      "a serial port's file follows its terminal")
check("return &console_ttys[vt];" in function_body(tty_c, "tty_vt_async_key"),
      "a console follows its terminal")
check("tty_controlling_async_key" not in tty_c and "tty_controlling_async_key" not in read("TTY_H"),
      "no function names a controlling terminal as a key")
check(".async_key = pty_master_async_key," in tty_c and
      ".async_key = pty_slave_async_key," in tty_c and
      ".async_key = tty_port_async_key," in tty_c,
      "the pty master, the pty slave and the serial port carry their keys")

# The console devices carry theirs.
console = read("CONSOLE_DEVICE_C")
check(".async_key = vt_async_key," in console and
      ".async_key = console_async_key," in console,
      "the virtual terminals and the console carry their keys")
controlling = console[console.index("controlling_tty_ops = {"):]
controlling = controlling[:controlling.index("};")]
check("async_key" not in controlling and "controlling_async_key" not in console,
      "/dev/tty has no key, so a request for notification on it is refused")
check("tty_vt_async_key(vt)" in function_body(console, "vt_async_key") and
      "tty_vt_async_key(vt)" in function_body(console, "console_async_key"),
      "the virtual terminal and console keys ask the terminal code")
check("vt = console_file_vt(file);" in function_body(console, "console_async_key"),
      "the console follows the terminal poll and read observe")

# The device layer forwards.
cdev = read("CDEV_C")
forward = function_body(cdev, "cdev_async_key_file")
check("device->ops->async_key == NULL" in forward and "key = device->ops->async_key(file);" in forward,
      "cdev_async_key_file asks the device, and a device without one cannot be followed")
check(".async_key = cdev_async_key_file," in cdev, "the device file operations carry the key")
check("const void *(*async_key)(struct file *);" in read("CDEV_H"),
      "struct cdev_ops has the key operation")

print("tty-async-static-test: " + ("FAIL" if failed else "PASS"))
sys.exit(failed)
PY
