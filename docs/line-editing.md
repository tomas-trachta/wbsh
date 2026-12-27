# Line editing

The interactive line editor of wbsh: history, predictions, completion,
highlighting and key bindings.

- **History:** persistent, with a searchable list on `Ctrl-R` (see below).
- **Predictions:** the rest of the best matching history entry appears as dim
  ghost text. Entries whose last run failed are never suggested.
- **Completion:** programmable, plus per-tool completion for git, docker, npm,
  cargo and kubectl.
- **Kill ring:** kills are kept, and yanking cycles through them.
- **Syntax highlighting:** the line is coloured as you type (see below).

## Syntax highlighting

Command words are green when they name a builtin, function, alias or program
on `PATH`, and red when they name nothing. Keywords, strings, expansions,
comments and options get colours of their own, and paths that exist are
underlined. Lines that continue an unfinished command are coloured in context.
Command lookups come from memory (`PATH` is listed once, off the typing thread)
and paths on network drives are never probed, so a key costs about 20 µs more.

Highlighting is on by default and off under `NO_COLOR` or `TERM=dumb`. In
`~/.inputrc`:

```
set syntax-highlight off
set syntax-highlight-colors command=1;32:unknown=31:keyword=35
```

`WBSH_HIGHLIGHT` takes the same `role=SGR` list and wins over `.inputrc`. The
roles are `command` (32), `unknown` (31), `keyword` (35), `string` (33),
`variable` (36), `comment` (90), `operator` (none), `option` (94) and `path` (4).
`0` turns a role's colour off. The colours are the 16 ANSI ones, so wbshterm
draws them in its theme's palette.

## Searching history

`Ctrl-R` searches as in bash: what you type is looked for in the whole history
and the newest match stands in the line. Below it wbsh lists the other matches,
each command once, with its age (red when it failed). Commands that hold the
query come first, newest first; after them come fuzzy matches, so `gcm` finds
`git commit -m`. Case is ignored until the query has a capital, which also
leaves the fuzzy matches out.

| Keys | Action |
|------|--------|
| `↓`, `Ctrl-R`, `Ctrl-N` / `↑`, `Ctrl-S`, `Ctrl-P` | next / previous match |
| `PgDn / PgUp`                        | a list further / back |
| `Ctrl-D`                             | only commands run in this directory, or all again |
| `Enter`                              | run the match |
| `Esc`                                | keep the match in the line |
| `Ctrl-G`                             | back to the line as it was |
| any other editing key                | keep the match and do its own job there |

The line under the list tells where the chosen command ran, how long it took and
its exit status when that was not 0. The history file keeps this, and the time,
for every command typed at the prompt; entries from before wbsh kept it have
none.

For the one-line search of bash, and for Up and Down that walk every entry, put
this into `~/.inputrc`:

```
set history-list off
"\e[A": previous-history
"\e[B": next-history
```

## Keys

Bindings follow readline's emacs mode. `Esc` followed by a key works as Alt
with it, and AltGr characters type as usual. For vi keys, use `set -o vi` (or
`set editing-mode vi` in `~/.inputrc`). `set -o emacs` sets the emacs keys
again.

**Moving**

| Keys | Action |
|------|--------|
| `← / →`, `Ctrl-B / Ctrl-F`           | move by one character |
| `Alt-B / Alt-F`, `Ctrl-← / Ctrl-→`   | move by one word |
| `Home / End`, `Ctrl-A / Ctrl-E`      | start / end of line |

**Completion and history**

| Keys | Action |
|------|--------|
| `Tab`                                | complete; second `Tab` lists candidates |
| `→` at end of line                   | accept the inline prediction |
| `Ctrl-→`, `Alt-F` at end of line     | accept its next word |
| `↑ / ↓`                              | walk the entries that start with what is typed; all of them on an empty line |
| `Ctrl-P / Ctrl-N`                    | walk history |
| `Ctrl-R` / `Ctrl-S`                  | search history backward / forward |
| `Esc` / `Ctrl-G`                     | cancel the search |
| `Alt-.` / `Alt-_`                    | insert the last word of the previous command (repeat: older ones) |

**Editing**

| Keys | Action |
|------|--------|
| `Ctrl-U / Ctrl-K`                    | kill to start / end of line |
| `Ctrl-W`                             | kill the previous whitespace-separated word |
| `Alt-Backspace / Alt-D`, `Ctrl-Del`  | kill the previous / next word |
| `Ctrl-Y`, `Alt-Y`                    | yank the last kill, then cycle older kills |
| `Ctrl-T` / `Alt-T`                   | swap characters / words |
| `Alt-U / Alt-L / Alt-C`              | upcase / downcase / capitalize the word |
| `Ctrl-_`, `Ctrl-X Ctrl-U` / `Alt-R`  | undo / undo every change to the line |
| `Ctrl-V`                             | paste from the clipboard |

**Everything else**

| Keys | Action |
|------|--------|
| `Ctrl-X Ctrl-E`                      | edit the line in `$VISUAL` / `$EDITOR` (default notepad), then run it |
| `Ctrl-O`                             | run the line, then show the next history entry |
| `Alt-#`                              | comment out the line and keep it in history |
| `Ctrl-L`                             | clear the screen |
| `Ctrl-C`                             | abandon the line |
| `Ctrl-D` (empty line)                | exit |

## Completing file names

- Names are quoted the way the word was typed (`"My Doc` → `"My Documents/`) or
  get backslashes (`My\ Documents/`).
- The value after `=` completes on its own (`--file=./sr`).
- Names match regardless of case. Put `set completion-ignore-case off` in
  `~/.inputrc` to change that.

## Changing bindings

The `bind` builtin changes them for the session:

- `bind -p` lists the bindings.
- `bind -l` lists the commands.
- `bind -x` runs a shell command with `READLINE_LINE` / `READLINE_POINT`.

`~/.inputrc` (or `$INPUTRC`) is read before `.wbshrc` and takes readline's
syntax, including `$if mode=emacs` ... `$endif` and `$include`:

```
"\C-t": transpose-chars
Meta-q: upcase-word
"\ez": "macro text"
set bell-style none
```

## Help with mistakes

At the prompt, and only there, wbsh says more than bash when a command fails:

```console
$ gti status
wbsh: gti: command not found
wbsh: did you mean `git`?
$ cd C:\Users\me
wbsh: cd: C:Usersme: No such file or directory
wbsh: a backslash outside of quotes is removed; write 'C:\Users\me' or C:/Users/me
```

Nothing is run in place of what you typed. A `command_not_found_handle`
function takes the place of the first hint.

`shopt -s cdspell` lets `cd` correct one wrong, missing, extra or swapped letter
in each part of a path, and `shopt -s autocd` goes to a directory typed as a
command. Both are off by default, as in bash; put them into `~/.wbshrc`.

`help` lists the shell builtins, keywords and carried commands. `help NAME`
explains one (`help for`, `help '[['`), `-s` shows only how it is written and
`-d` one line about it.
