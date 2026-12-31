# Calculator

This document describes the architecture of Calculator
(`userland/desktop/calculator/`, prefix `calc_`, and `number_` for its
decimal arithmetic): how it is layered, how it works numbers out, and the
decisions a change to it must keep.

## Scope

Calculator is Keiland's calculator: a whole expression is typed and worked out
when `=` is pressed, with the answer so far shown under it.  It has Basic and
Scientific keys, a history of calculations in a file, and the clipboard.  It
is used with the mouse, fingers or the keyboard, and needs no service and no
network.

## Layers

A lower layer includes no header of an upper one.  Everything below the engine
knows nothing of libkeiland; the keypad, the layout and the input use only its
rectangle.  Only the window allocates memory.

```
main -> window -> view, view-keys, view-lines, view-text, history-view, menu
                  layout, keypad, input
                  names
                  engine
                  format -> paste, history
                  evaluate
                  number -> expression
                  number -> number-root -> function -> angle, hyperbolic
```

| File | What it holds |
| --- | --- |
| `number.c`, `number-root.c` | The decimal number, its arithmetic, rounding and text; square and cube roots |
| `function.c` | Logarithms, exponentials, powers, roots and the factorial |
| `angle.c`, `hyperbolic.c` | The trigonometric and hyperbolic functions and their inverses |
| `expression.c` | The expression being typed: items, the caret, the rules of the keys, its written form |
| `evaluate.c` | Working an expression out |
| `format.c` | Numbers and items as text, with the signs of the language |
| `paste.c` | Reading a pasted text |
| `history.c` | The calculations made and their file |
| `engine.c` | What the calculator does: the expression, the answers, undo |
| `names.c` | Functions and constants typed by name |
| `input.c`, `keypad.c`, `layout.c` | Keys and characters into the engine, the fingers on the keys, where everything stands |
| `view*.c`, `history-view.c` | Drawing |
| `menu.c`, `window.c`, `main.c` | The System Menu and titlebar, the window and its input, the program |

The panes beside the calculator come from the shared `userland/desktop/panes/`
(see [keiland.md](keiland.md)).

## Numbers

A number is decimal: one digit to a byte, a power of ten, a sign and a mark
that no digit was ever dropped.  A value keeps 34 significant digits, rounded
half to even; functions work with 45 and round once at the end; 15 digits are
shown, a half going away from zero, with a power of ten for large and small
ones.

`double` is not used anywhere in the computation.  A value a person typed
stays exactly that value, 0.1 + 0.2 is 0.3, and the same calculation gives
the same digits on every machine.

The exact mark matters for sums: when either operand has lost digits and their
sum falls more than 31 places below the larger of them, what is left is only
their rounding and the sum is 0.  An exact sum is never treated so.  In degrees
the angles are split without loss, and the multiples of 30, 45 and 90 degrees
whose answers are exact are given exactly; `tan 90` has no answer.

## The expression

The expression is a list of items with a caret, not a string of characters.  A
function is one item with its parenthesis (`sin(` is deleted as one), an
answer put into it is one item that keeps every digit, and nothing has to be
read back from the screen's text, so no reading is ambiguous.

`calc_evaluate` reads the items by recursive descent, the weakest first:

| Level | Items |
| --- | --- |
| expression | `+`, `-` between terms |
| term | `*`, `/`, and a factor with no sign before it, which multiplies |
| unary | a sign before a value |
| power | `^`, root (the right side takes its own sign; right to left) |
| postfix | `%`, `!`, square |
| atom | number, constant, value, parenthesis or function |

A percent divides by 100, except alone at the end of a term that is added or
taken: `a + b%` adds `b` percent of `a`.  Missing closing parentheses are taken
at the end; an expression that is not finished is told before one that has no
answer.

Keys enter items under the rules of a calculator (`expression.c`): an operator
takes the place of the one before it, a second point is refused, and what would
mean nothing is not taken.  A key that puts several items in does so as one
change (`calc_engine_press_items`), so one undo takes it back.

## Pasting

A pasted text is read strictly: it is taken only when every part can be read
and the keys would change nothing in it.  Full-width letters and the many
spaces are made plain and the language's point and group sign are understood.
A text that could mean two things is refused rather than guessed.

## Keys and fingers

The keypad follows its own contacts: each finger and the mouse's button holds
the key it went down on and enters it when it lifts over it, so that two thumbs
can type at once and a second press does not wait for the first to lift.  A held
Backspace repeats.  The keys are therefore followed by the calculator itself,
not by the input library's widgets.

The calculator does not turn on text input: the keys are its keyboard, and an
input method and the on-screen keyboard stay away.

## History

Each calculation made with `=` is kept, the newest first, up to 200.  The file
`history` in `$XDG_DATA_HOME/keiland/calculator/` (by default under
`~/.local/share`) begins with `calculator-history 1`; each line after it holds
the time, the angle's unit, the expression in its written form and the answer,
TABs between.  The folder is 0700 and the file 0600.  A broken line is skipped;
a file of another form is never written.

Several windows share the file.  A save reads it again, takes out the lines
this window removed, adds the calculations it made and replaces the file in one
step (a new file, flushed, renamed over the old one), so that another window's
calculations stay.  From the reading to the replacing it holds the `flock` lock
of `history.lock` in the same folder, so that windows saving at the same time
wait for each other.

## Privacy

What is typed and worked out is never written to a log or to standard error.
The history file is the only place it is stored, it is readable by its user
alone, and it can be turned off.
