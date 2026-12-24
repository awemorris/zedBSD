# Examples of license indexes

Directories of licenses, right and wrong, with what is to be found in each.
The form of an index (`+LICENSE`) is in licenses(5). The test of the reader
in Settings (`tests/license-index-host-test.sh`) reads these, and a check of
an index is to read the same ones, so that both agree on every example.

## A case

- `CASE/D/` is the directory of licenses: the index and the texts. It may
  hold symbolic links and a sub directory.
- `CASE/expect` says what is to be found.
- A file beside `D` (`CASE/outside`, `CASE/index`) is what a link in `D`
  points to.

## expect

The first line is the verdict of a check of the index:

| Line | Meaning |
| --- | --- |
| `check ok` | no fault |
| `check warning` | only keys that are not known |
| `check error` | any other fault |

The other lines are what a reader shows, in this order.

1. `noindex`, when the directory has no usable index. There are no items
   then, and every name of the directory follows as in 4, `+LICENSE` among
   them.
2. For each item, in the order of the index:
   - `item NAME|VERSION|LICENSE` (VERSION empty when the index gives none);
   - one line for each name of `files`, in their order: `file NAME`;
   - one line for each name of `extra`, in their order: `extra NAME`.
3. `dropped N`, when N items were dropped for a fault (no line when none
   was, or when the index could not be used at all).
4. The names that no item holds, in the order of their bytes: `other NAME`.

In 2 and 4, a name that is not a file that can be opened is written
`unreadable NAME` instead: a symbolic link, a file that may not be read, a
special file, or a directory, which is written `unreadable NAME/`.

A reader does not use `www` and `note` to decide anything, and expect does
not list them.

## The cases made by the test

The limits (a line of 1023 bytes, an index of 65536 bytes, 256 items, and
one past each) and the files that cannot be opened are not kept in git.
`generate.py OUT` writes them into `OUT` in the same form.
