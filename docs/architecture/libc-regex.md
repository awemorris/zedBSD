# Regular expressions of the C library

Status: current

The C library's `regcomp`, `regexec`, `regerror` and `regfree` are zedBSD's
own implementation of the basic and extended regular expressions of
POSIX.1-2024 (XBD chapter 9 and XSH `regcomp`). The source is in
[src/libc/regex](../../src/libc/regex/) and is written in C89 without compiler
extensions, so it also builds for the programs that are moved to other systems
(the `vi` of the Windows terminal, among others). The interface is the header
[`<regex.h>`](../../include/libc/regex.h), whose layout and constant values are
part of the ABI. The manual page is `regcomp(3)`.

## Goals

- The answer of the standard: the leftmost match and the positions of the
  subexpressions that its rules give.
- No backtracking, and a polynomial time, for an expression without a
  back-reference.
- A back-reference is answered as well, with no limit on the length of the
  string or on the steps of the search; only a lack of memory stops it.
- One compiled expression can be used by several threads at once. What a match
  needs is allocated for each call and freed before the call returns.

## Files

The dependencies run one way, from the top of the table to the bottom.

| File | Part |
| --- | --- |
| `rx-base.c` | The character type, the limits, sets of positions, the handling of one character (decoding, case folding, word characters) |
| `rx-set.c` | The set of characters of a bracket expression |
| `rx-tree.c` | The tree of an expression: its nodes, the copying of bounded repetitions, the marks that the matcher reads |
| `rx-parse.c` | The parser of basic and extended expressions, with bracket expressions and the locale |
| `rx-prog.c` | The programs (state machines) made from the tree, forward and backward |
| `rx-text.c` | The subject, the window of characters, the assertions |
| `rx-nfa.c` | Running the states over the subject: the search for the leftmost match and the sweep of a part of it |
| `rx-scan.c` | The table of the places where a character is taken, and the scan that uses it |
| `rx-resolve.c` | The positions of the subexpressions inside a match |
| `rx-walk.c` | The positions of the subexpressions where there is only one way to divide a match |
| `rx-memo.c` | What the back-reference search remembers |
| `rx-search.c` | The search for expressions with back-references |
| `rx-chain.c` | The matcher of an expression with back-references that is one straight line |
| `rx-api.c` | `regcomp`, `regexec`, `regfree` |
| `rx-error.c` | `regerror` |

The interface of a part is in the header of the same name, `rx-scan.h`,
`rx-walk.h` and `rx-chain.h` among them. `rx-compiled.h` holds the structure of
a compiled expression.

## How a match is found

`regcomp` parses the pattern into a tree, writes a bounded repetition out as
copies of its operand, and makes two programs from the tree: one that runs
forward and one that runs backward. A node of the tree has an entry and an
exit in each program, so any part of the expression can be run on its own.

From the forward program `regcomp` also makes a table of the places where a
character is taken, each with the places, or the end of the expression, that
can come next. For an expression with few places and subexpressions it makes a
second table, of what each of those steps does to the subexpressions, and for
an expression with back-references that is one straight line it lays that line
out. `regexec` only reads what was made.

`regexec` then works in up to four steps.

1. **Scan.** Only the places that took the last character are carried over the
   subject, so that no instruction that takes none is followed. Positions where
   no match can begin, and runs of characters that leave the one thread where it
   is, are passed over. An expression too large for the table is run as the
   program's states instead. The scan finds the leftmost start and an end: the
   longest that begins there, or, where every minimal repetition is of single
   characters, the shortest. The time is at most the length of the subject times
   the size of the program. This is all an expression needs when only the whole
   match, or only whether there is one, was asked for.
2. **Walk.** When positions of subexpressions are wanted and the end of the
   match is known, a small expression is first divided by one pass backward over
   the match, which finds the places the end can still be reached from, and one
   pass forward, which writes the subexpressions. Wherever two ways are left it
   gives up, so it never chooses between them.
3. **Window.** The characters of the match are written into an array.
4. **Resolver.** The parts of the match are decided from left to right. A part
   is given the ends from which the rest of the expression can still reach the
   end of the match, found as sets of positions by running the part forward and
   the rest backward, so no choice is ever taken back.

A minimal repetition of more than single characters leaves the end of the match
open after the scan. The search described below is then run on a short part of
the subject, and on longer ones while the text past the part matters; a match
that is not settled that way is found in a window up to the end of the subject,
and the resolver divides it.

An expression with a back-reference takes another path. The programs treat a
back-reference as any string, so the scan gives the first position where a match
could begin. A straight line (characters, repetitions of one character,
anchors, subexpressions and back-references one after another, with no
alternation, no minimal repetition and no repeated subexpression) is then
matched from one start after another, going back only over the lengths of its
repetitions. The steps of one start, and of all of them for the text passed, are
bounded; a start that would take more is left, with the rest of the subject, to
the **search**.

The search walks the same choices in the same order as the resolver, and asks,
before it takes one, whether it can be carried to the end; the sets of positions
that the programs give for this are too large but never too small. It does not
use the C stack; what it has to come back to is on the heap, and it remembers
the states it has tried (where it stands, what it still has to do and the
positions of the groups that a back-reference reads), so that none is tried
twice. It too begins with short parts of the subject. That set of states has no
limit of its own; when memory runs out `regexec` returns `REG_ESPACE`. A cache
of sets of positions is kept within 8 MiB and can be dropped without changing
any answer.

## What is matched

- The match begins as far left as it can. Without a minimal repetition it is
  the longest that begins there.
- Within it, the subpatterns are matched from left to right, each as long as
  the ones before it allow. Of branches that reach the same length, the first
  is used.
- A minimal repetition (`*?` and the other forms, or every repetition of an
  extended expression under `REG_MINIMAL`) is as short as the rest of the
  expression allows, and so can end the match earlier. `REG_MINIMAL` has no
  effect on a basic expression.
- A repeated subexpression reports its last repetition. What is inside it and
  took no part in that repetition is -1. A repetition matches the empty string
  only when the minimum count needs it, or when it has no other match.
- A back-reference matches what its group matched, without regard to case
  under `REG_ICASE`. A group that took no part, including an inner group that
  did not match in the last match of the group around it, matches nothing.
- `REG_STARTEND` is an extension: a range of bytes is the subject, a NUL byte
  inside it is an ordinary character, and with `REG_NOTBOL` the character before
  the range is looked at by the word assertions and, with `REG_NEWLINE`, by
  `^`.
- The word assertions `\<`, `\>`, `\b` and `\B`, the classes `\d`, `\s`, `\w`
  and their opposites, and the other escapes are extensions.

## Characters and locale

A character is what `mbrtowc` reads with a conversion state of the call's own,
so threads share none; an ASCII byte is read without a call. A byte that begins
no character matches no part of an expression, not even `.` or a negated
bracket expression, and the search goes on after it. A pattern with such a byte
is invalid.

Collating symbols `[.x.]` and equivalence classes `[=a=]` follow the collation
tables of the locale in use, and a collating element of several characters is
matched as that sequence and left out of a negated list. A range is by code
point. Character classes are those of `wctype`.

## Limits

| Limit | Value | Beyond it |
| --- | --- | --- |
| Repetition count in `{m,n}` | 255 (`RE_DUP_MAX`) | `REG_BADBR` |
| Nesting of subexpressions and repetitions | 255 | `REG_ESPACE` |
| Nodes of the tree after the copies | 262144 | `REG_ESPACE` |
| Instructions of the programs | 1048576 | `REG_ESPACE` |
| Collating elements of one bracket expression | 64 | `REG_ESPACE` |
| Length of a character class name | 14 bytes | `REG_ECTYPE` |

The faster ways have bounds of their own, past which the slower way is taken
and nothing fails.

| Faster way | Bound |
| --- | --- |
| Table of the scan | 4096 places, and a number of ways and of work that grows with the program |
| Walk | 64 places, 15 subexpressions, 1024 steps and 4096 marks in its table |
| Straight line with back-references | 32 items, 9 subexpressions, a tree 8 deep |
| One start of a straight line | 4096 steps |
| All its starts together | 16384 steps and 128 for each byte passed |

The deepest expression these limits allow uses a few hundred kilobytes of the
C stack in `regcomp` and `regexec`; a thread with a very small stack cannot use
one. No limit is put on the time or the steps of a match.
