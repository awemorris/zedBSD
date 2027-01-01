# Tests

Tests that run on the host. Each `NAME-host-test.sh` builds what it needs from
this tree, runs it and prints one last line with the result; it is run on its
own from the top of the tree:

    sh tests/NAME-host-test.sh

`NAME-host-test.c` (or `.py`) beside it is the test itself. Files with other
names are parts the tests share: stand-ins for hardware and servers, and data.
Work files go below `build/tmp`.
