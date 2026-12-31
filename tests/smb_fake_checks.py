# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""What the self tests of the fake SMB server share: counting the checks,
and running a server with one client against it."""

from smb_fake_server import Options, Server
from smb_fake_client import Client, ClientError
from smb_fake_wire import Violation


class Checks:
    """Counts the checks of the self test and prints the ones that fail."""

    def __init__(self):
        self.count = 0
        self.failed = 0

    def check(self, name, condition):
        self.count += 1
        if not condition:
            self.failed += 1
            print("FAIL " + name)
        return condition


def make_options(directory, **changes):
    options = Options()
    options.shares = {"data": directory}
    options.users = {"kei": "pw"}
    for name, value in changes.items():
        setattr(options, name, value)
    return options


def run_session(checks, name, directory, client=None, server=None, share="data", echoes=3):
    """One whole session: the client must end it and the server see no violation."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    reason = None
    try:
        handle = Client(port, **(client or {}))
        handle.session_run(share, echoes)
    except ClientError as error:
        reason = error.reason
    except Violation as error:
        reason = "client violation " + str(error)
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    checks.check("%s (client %s)" % (name, reason), reason is None)
    checks.check("%s violations %s" % (name, instance.violations()), not instance.violations())
    return instance


def attempt(checks, name, directory, expected, client=None, server=None, echoes=3, share="data", action=None):
    """A session that must end with the client's reason expected (None: no error)."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    reason = None
    try:
        handle = Client(port, **(client or {}))
        if action is None:
            handle.session_run(share, echoes)
        else:
            action(handle)
    except ClientError as error:
        reason = error.reason
    except Violation as error:
        reason = "client violation " + str(error)
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    checks.check("%s: client says %s, expected %s" % (name, reason, expected), reason == expected)
    return instance


def expect_violation(checks, name, directory, action, server=None, word=""):
    """The client breaks a rule: the server logs a violation and closes."""
    instance = Server(make_options(directory, **(server or {})))
    port = instance.start()
    handle = None
    closed = False
    try:
        handle = Client(port)
        try:
            action(handle)
            handle.read_frame()
        except ClientError as error:
            closed = error.reason == "cut"
    finally:
        if handle is not None:
            handle.close()
        instance.stop()
    lines = instance.violations()
    checks.check("violation %s closes" % name, closed)
    checks.check("violation %s logged %s" % (name, lines), len(lines) == 1 and word in lines[0])
