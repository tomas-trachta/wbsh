# wbshterm

A terminal for wbsh: a Win32 window that hosts an unmodified `wbsh.exe` on a
pseudoconsole, parses its VT output into a cell grid, and paints that grid
with Direct2D and DirectWrite.

![wbshterm at startup: the screenfetch panel, Catppuccin Mocha theme](../preview_terminal.png)

**M5 is done** — the shell and the terminal talk to each other. wbsh marks
its prompts and commands, so scrollback is navigable by command and a
command's output can be copied on its own; the title bar follows the
working directory; and `fzf` hands its list over to be drawn as a real
overlay. Everything M4 brought — nine themes, any font, cursor styles, live
config — is still here. Text also rewraps when the window changes size
(see [Resizing](#resizing)).

## Install

Grab `wbshterm-setup-x64.exe` from the
[Releases](https://github.com/tomas-trachta/wbsh/releases) page. It is
per-user, needs no administrator rights, installs to
`%LOCALAPPDATA%\Programs\wbshterm`, and bundles `wbsh.exe` — the terminal
looks for the shell next to itself first, so nothing else is needed.

The optional tasks are a desktop shortcut, adding the folder to your `PATH`,
and an "Open wbshterm here" entry in the Explorer right-click menu.
`wbshterm-<version>-portable-x64.zip` is the same payload without an
installer. Your settings and themes in `%APPDATA%\wbshterm` are left alone
when you uninstall.

Beside the terminal sit `conpty.dll` and `OpenConsole.exe`: Microsoft's
current pseudoconsole, the one Windows Terminal ships, under the MIT
licence. Windows 10 never updates the console built into it, and the one
it froze in 2019 turns a busy program into a slow trickle; the bundled one
hands over a large write about five times faster and reflows on its own.
Delete the two files and the terminal falls back to the system console.

## Build and run

`wbshterm.vcxproj` is part of `wbsh.sln`, so Visual Studio and msbuild build
it like any other project. It depends on `wbsh`, which puts `wbsh.exe` next
to `wbshterm.exe` in `x64\$(Configuration)\` — where the terminal looks for
it first.

```powershell
msbuild ..\wbsh.sln /t:wbshterm /p:Configuration=Release /p:Platform=x64
```

`build.ps1` builds the same sources without Visual Studio, to
`wbshterm\build\`. Both paths compile at `/W4 /WX`; keep them
flag-compatible. Only the msbuild path runs the style checker
(`tools\check_style.py`) and copies the bundled ConPTY files.

`conpty\` holds the pinned `Microsoft.Windows.Console.ConPTY` package:
`conpty.dll`, `OpenConsole.exe`, its licence, and its version with the
SHA-256 hash of each binary in `VERSION.txt`. They are checked
in so a clone builds offline; the project's post-build step copies them
next to `wbshterm.exe`, and `conpty\fetch.ps1` refreshes them after a
version bump. `pty.cpp` looks for the DLL beside the executable and takes
`CreatePseudoConsole` from kernel32 when it is not there.

```powershell
.\build.ps1
.\build\wbshterm.exe                 # the terminal
.\tests\smoke.ps1                    # self-test, snapshot, replay determinism
.\stress\stress.ps1                  # load, fuzz and security suites; see stress\README.md
```

## Modes

The window is the point, but the headless modes are how this thing is
tested — a terminal that can only be checked by looking at it cannot be
checked in CI.

| Mode | What it does |
| --- | --- |
| *(no arguments)* | Opens the window on a wbsh session. |
| `--selftest <report.txt>` | Parser and grid checks plus one live pty session; exit code is the verdict. |
| `--snapshot <out.png>` | Runs a session headlessly and paints the finished grid to a PNG. |
| `--record <out.raw>` | With `--snapshot` or in the window, also writes every byte the pty produced. |
| `--replay <in.raw>` | Parses a recording with no shell; `--dump <txt>` writes the grid as text, `--snapshot` (put it before `--replay`) paints it. |
| `--fetch` | Prints the startup panel (see [The startup panel](#the-startup-panel)). |
| `--listen` | Shows nothing; holds the new-window key and the drop-down's, and opens a window on them (see [Opening another window](#opening-another-window)). |
| `--drop-down` | Starts the drop-down terminal, or shows or hides the one that is running (see [A terminal that drops down](#a-terminal-that-drops-down)). |
| `--scroll <n>` | With `--snapshot`, scrolls back n lines before painting. |
| `--select <r:c-r:c>` | With `--snapshot`, highlights a selection in absolute rows. |
| `-d <folder>`, `--profile <name>`, `--tab` | Opens the window, or a tab of an open one, there or with that profile (see [Profiles](#profiles)). |
| `--config <path>` | Uses this settings file instead of the one in %APPDATA%. |

`--feed "ls --color\r"` types into any session (`\r` is Enter, `\e` is
Escape, and `\x1b[A` spells any byte), `--size 100x30` sets the grid, and
`--shell` / `--args` pick a different program to host. In snapshot mode,
`--delay`, `--gap` and `--settle` set the wait in milliseconds before the
first feed, between feeds, and how long the output must stay quiet
before the paint (400, 400 and 600 by default).

Record-then-replay is the test strategy: a recording is deterministic, so a
grid dump taken from one is a golden file, and a rendering bug can be told
apart from a parsing bug by replaying the same bytes.

```powershell
.\build\wbshterm.exe --snapshot out.png --feed "ls --color -la\r" --size 100x24
.\build\wbshterm.exe --replay session.raw --dump grid.txt --size 100x24
```

## Modules

| File | Responsibility |
| --- | --- |
| `pty.h/.cpp` | `PtySession`: pseudoconsole, pipes, child lifetime. Loads `conpty.dll` from beside the executable, else uses the system one. |
| `vtparse.h/.cpp` | Bytes to VT actions (DEC state machine) and UTF-8 decoding. |
| `screen.h/.cpp`, `screen_vt.cpp`, `screen_cluster.cpp` | The cell grid: printing, cursor motion, erase, scroll, SGR, query replies, tab stops, hyperlinks, OSC 52, and grapheme clusters. |
| `cell.h` | One cell of the grid, and its colour sentinels. |
| `history.h/.cpp` | Scrollback that has left memory: lines in a temporary file, read back on demand. |
| `search.h/.cpp` | Search across the whole session, disk history included. |
| `search_match.h/.cpp` | What a line holds of the query: text or an expression. The expressions are the shell's own (`wbsh/src/posixregex*.cpp`), compiled in. |
| `search_count.h/.cpp` | How many matches there are and which one is shown, counted in the background. |
| `kitty_keys.h/.cpp` | The kitty keyboard protocol: its flags, their stack, and keys as it spells them. |
| `keymap.h/.cpp` | Key presses to bytes: modifiers, cursor-key modes, paste bracketing. |
| `view.h/.cpp` | What the window looks at: scroll position and selection, in absolute rows. |
| `scrollbar.h/.cpp` | The thumb in a pane's margin: rows to pixels, and back for a drag. |
| `file_links.h/.cpp` | A printed path with its line and column, and the editor command that opens it. |
| `screen_links.h/.cpp` | The link under a cell: an OSC 8 hyperlink, a URL in the text or a path, and the cells it covers. |
| `config.h/.cpp` | The settings file: parsing, defaults, and the file written on first run. |
| `theme.h/.cpp` | The built-in colour schemes. |
| `titlebar.h/.cpp` | Where the caption's lights sit, and what the pointer is over. |
| `menu.h/.cpp` | The right-click menu: what it offers, and what a click meant. |
| `picker.h/.cpp` | The overlay list: fuzzy matching, filtering and selection. |
| `box_input.h/.cpp` | What a key or a paste means while the search box or the picker is open. |
| `charwidth.h/.cpp`, `charwidth_ucd.h/.cpp` | How many cells a character takes: zero, one or two. The table is generated by `tools\gen_charwidth.py`. |
| `utf8.h/.cpp` | UTF-8 encoding, and the UTF-16 conversions the window needs. |
| `session.h/.cpp` | Pty + parser + grid + reader thread; the grid is touched by one thread only. |
| `pane.h/.cpp` | One shell in a rectangle: its session, view and overlay. |
| `pane_tree.h/.cpp` | The split layout: splitting, closing, and slicing the client area. |
| `tabs.h/.cpp` | The tabs: each one a split tree, their order, and which one is shown. |
| `close_request.h/.cpp` | What closing a pane, a tab or the window ends, and the question asked before it. |
| `tab_strip.h/.cpp` | Where each tab, its close mark and the new-tab button sit, and what the pointer is over. |
| `font.h/.cpp` | DirectWrite faces and the measured cell box. |
| `render.h/.cpp` | Direct2D painting of a grid onto any render target. |
| `render_marks.cpp`, `render_tabs.cpp` | The command marks beside each prompt, and the tab strip. |
| `window.h/.cpp` | The Win32 window and its frame, message handlers, key encoding, pane commands, and the status bar. |
| `window_mouse.cpp`, `window_keys.cpp`, `window_uia.cpp` | The window's mouse reports, win32-input-mode keys, focus reports and IME placement, and its answers to the accessibility provider. |
| `window_tabs.cpp` | The window's tabs: opening and switching them, and the keys, clicks and menu that do it. |
| `profile.h/.cpp`, `window_profiles.cpp` | Profiles: their folders and themes, and the command line of one more window. |
| `handoff.h/.cpp` | Asking a window that is open to open a tab. |
| `attention.h/.cpp`, `window_attention.cpp` | Notices, progress and ended commands: reading them, and what is done about them. |
| `notifier.h/.cpp` | Windows notifications, the flashing taskbar button and its progress. |
| `base64.h/.cpp` | Decoding base64 in OSC 52 and OSC 99. |
| `window_tab_look.cpp`, `tab_name.h/.cpp` | What a tab is called and its colour, renaming it, and the tabs that do not fit. |
| `window_links.cpp` | Ctrl and the mouse on a link: the underline, the hand, and what a click opens. |
| `window_select.cpp`, `copy_mode.h/.cpp` | Selecting with the mouse, scrolling past an edge, and with the keyboard. |
| `window_placement.cpp`, `placement.h/.cpp` | Full screen, and opening a window where the last one was closed. |
| `window_close.cpp` | Closing panes, tabs and the window, and asking first while a command runs. |
| `mouse.h/.cpp` | Mouse arithmetic: pixels to DIPs, wheel deltas to lines, and the reports a program gets. |
| `uia.h/.cpp`, `uia_range.cpp`, `uia_text.h/.cpp`, `uia_host.h` | The UI Automation element with its text pattern and ranges, over a pure model of the text's units. |
| `script.h/.cpp`, `script_config.cpp`, `script_actions.cpp`, `script_internal.h` | `init.lua`: the embedded Lua host, the config tables and `wbshterm.actions`. |
| `fetch.h/.cpp` | The startup panel that `--fetch` prints. |
| `keyboard_hook.h/.cpp` | The keyboard hook that sees the new-window key in every program, on a thread of its own. |
| `listener.h/.cpp`, `hotkey.h/.cpp` | `--listen`: a hidden window holding the new-window key and the drop-down's while no terminal window is open. |
| `drop_down.h/.cpp`, `window_drop_down.cpp` | The drop-down: where it hangs, coming and going, and the focus it hands back. |
| `utils.h/.cpp` | Loads third-party utils through the SDK, and the status segments they add. |
| `status.h/.cpp` | A status bar segment: a label, a value, and the colour it takes. |
| `sysinfo.h/.cpp` | The machine's readings for the status bar: load, memory, disk, battery. |
| `snapshot.h/.cpp` | Off-screen WIC target and PNG encode. |
| `replay.h/.cpp` | Recording in, grid out, no shell involved. |
| `selftest.h/.cpp`, `selftest_*.cpp` | The headless checks. |
| `main.cpp` | Argument parsing and mode dispatch. |

## Input

`keymap.cpp` holds the encoding and nothing else — no window, no state — so
every combination is unit-tested rather than tried by hand.

| Key | Sent |
| --- | --- |
| Arrows, Home, End | `CSI A`…`CSI F`, or `SS3` in application cursor mode (DECCKM) |
| With modifiers | `CSI 1;<mod><final>`, where mod is 1 + shift + 2·alt + 4·ctrl |
| Insert, Delete, PageUp/Down | `CSI 2~`, `CSI 3~`, `CSI 5~`, `CSI 6~`, modified as `CSI 3;2~` |
| F1–F4 / F5–F12 | `SS3 P`…`SS3 S` / `CSI 15~`…`CSI 24~` |
| Backspace | DEL (0x7f); Ctrl+Backspace sends BS (0x08) |
| Ctrl+Space | NUL |
| Shift+Tab | `CSI Z` |
| Alt+*key* | the key's bytes, ESC-prefixed |
| Ctrl+V, Shift+Insert | paste, wrapped in `CSI 200~`/`CSI 201~` when the shell asked for bracketed paste; control characters other than Tab and line breaks are removed |
| Ctrl+V with a picture and no text on the clipboard | `ESC v`, the Alt+V that Claude Code on Windows reads the clipboard on |
| Files dropped on the window | their paths, space-separated and double-quoted where a path has a space, sent as a paste |

Plain typing is deliberately *not* encoded here: a press that carries no
meaning of its own falls through to the character message Windows already
produced, which is how layouts, dead keys and AltGr keep working without
this file knowing they exist. The one wrinkle is that Windows also produces
a character for a few keys that are handled here — Ctrl+Space, Shift+Tab,
Ctrl+V — so those, and only those, swallow the character that follows.

### Keys as console input records

The pseudoconsole asks for win32-input-mode (`CSI ?9001h`) when it starts,
and wbshterm answers it: every key press and release then goes over as
`CSI Vk;Sc;Uc;Kd;Cs;Rc _`, which the pseudoconsole turns back into the
exact input record a console program reads. PSReadLine, Far, the SDK's
`terminal_read_key` and every other console program can tell Ctrl+Enter,
Shift+Enter and Ctrl+/ apart, and they see key-ups, scan codes and the
modifier and lock state. A key that makes a character carries it, as the
layout produced it: AltGr characters, dead-key results and Alt+letter
included. A character with no key behind it (an IME's result, the emoji
panel) goes as a press and a release of no key. The window's own shortcuts
come first and never reach the program, keys held when the window loses
focus are released, and Alt+F4 still closes the window. The table above is
what goes out when no pseudoconsole asks for this, or while the search box,
the picker or a pane command reads keys.

Focus changes are reported too when asked for (`CSI ?1004h`): `CSI I`
when the window gains the focus or a pane is focused, `CSI O` when either
loses it. An IME opens its composition and candidate windows at the
cursor, in the terminal's font.

### The kitty keyboard protocol

Programs can ask for the [kitty keyboard
protocol](https://sw.kovidgoyal.net/kitty/keyboard-protocol/) with
`CSI > flags u`, `CSI = flags ; mode u` and `CSI < n u`, and find out about it
with `CSI ? u`. All five flags work: disambiguated escape codes, event types,
alternate keys, every key as an escape code, and the text with it. While a
program has any flag set, its keys go out this way rather than as input
records.

- The window's own shortcuts still come first, and a character AltGr typed is
  text, not Ctrl+Alt.
- Caps Lock and Num Lock are reported only with the "every key" flag. The
  protocol would have them on functional keys as well, but Windows Terminal
  leaves them off the arrows, and a program that looks for `CSI A` would miss
  it whenever Num Lock is on.
- The main and the alternate screen each have a stack of 16 flag sets. RIS
  clears both, leaving the alternate screen clears its own, and so does the
  end of a command (`OSC 133;D`): a program that crashed would otherwise
  leave a shell that can't read Ctrl+C.
- It is offered only with the bundled pseudoconsole. The one built into
  Windows 10 passes the request on but drops the keys that answer it.

### Screen readers

The window is a UI Automation element with the text pattern, so Narrator,
NVDA and other UIA clients can read the terminal. The text is the focused
pane's, from the oldest line of history to the live grid. Rows end in a line
break unless they wrap, and the trailing blanks of a row are dropped. A
client can move by character (a wide character is one), word, line, paragraph
(rows a soft wrap joins), page (a screenful) and document. It can search,
get each row's box on screen, select text and scroll a range into view.
With nothing selected, the selection is the cursor, which is how a screen
reader follows the caret. New output raises the text-changed and
selection-changed events, but only while a client is listening. A request
for all of the text is capped at a million characters, so a deep history
can't stall the window.

### The right Alt key

On a layout that uses the right Alt as AltGr — Czech, German, most of
Europe — Windows spells it as Ctrl+Alt, and a key that has no third-level
character produces nothing at all. Left to itself the press would vanish,
so the window looks the key up in the layout: where AltGr gives it a
character (`@` under V on a Czech keyboard) that character is typed, as it
is; where it gives none, the key goes out as Alt plus its own letter, the
way the left Alt would send it. Programs whose shortcuts want Alt on every
key can have it:

```ini
[keyboard]
right_alt = meta   # altgr is the default described above
```

With `meta` the right Alt is plain Alt everywhere, and the layout's AltGr
characters are typed from the other layout, or not at all.

### Full screen

`F11` covers the whole monitor, taskbar included, and `F11` again puts the
window back as it was. The caption and the tabs are hidden meanwhile; the
tab keys go on working. The right-click menu has it too, and
`wbshterm.actions.full_screen()` does the same from `init.lua`. Programs
that want F11 for themselves get it with an empty setting, or it can be
another key:

```ini
[keyboard]
full_screen = f11
```

### Profiles

A profile is another way to open a tab: PowerShell, cmd, WSL or ssh beside
wbsh, or wbsh in some project's folder and colours.

```ini
[profile.PowerShell]
command = powershell.exe -NoLogo
theme = nord

[profile.server]
command = ssh me@server.example
title = server

[profile.site]
directory = ~/projects/site
```

Everything in it may be left out. Without `command` it is the window's own
shell; `directory` takes a leading `~` and `%NAME%`, and so does `command`
take the latter; `theme` is any theme the terminal knows and holds for that
tab only; `title` names the tab as renaming it would.

With a profile in the settings there is an arrow after the `+`, and its menu
lists them (a right click on the `+` opens it too). `wbshterm --profile
server` starts with one, `wbshterm.actions.open_profile("server")` opens one
from a key, and `init.lua` can add to the list `wbshterm.config.profiles`. A
split and a duplicated tab run what their tab runs. A shell other than wbsh
says less about itself: without its marks there are no command blocks, and
without OSC 7 a duplicate starts in the profile's folder.

`wbshterm -d <folder>` starts in that folder; it goes before the profile's
own. `-d` and `--profile` open a new window, without the tabs that
`restore_session` keeps. With `--tab`, or always with

```ini
[tabs]
reuse_window = true
```

they open a tab in the window used last on this desktop, which then comes to
the front; "Open wbshterm here" in Explorer does as well. (The setting is
read from this file, not from `init.lua`.) There has to be a window with the
same settings file, with tabs turned on and no question open. An elevated
wbshterm always opens a window of its own, since the tab would not be
elevated, and so does one given `--shell`, `--args` or `--record`.

What one process hands the other is the name of a profile and a folder, never
a command, so nothing can be started this way that is not in the settings.

### Opening another window

`Ctrl+Alt+T` opens a new wbshterm from anywhere, the way it does on a
Linux desktop. With no window open, `wbshterm --listen` answers it: the
installer starts it at sign-in (an entry under the user's `Run` key), and
it shows nothing, follows the setting below, and opens each window in the
profile folder with the user's current environment. Unticking the
installer's option puts the key on the Start Menu shortcut instead, which
works too but slowly: Explorer takes about three seconds to answer a
shortcut's key. A running window watches for the key itself, with a
keyboard hook, so the window it opens gets that window's `--config` and
`--shell` (though not its `-d`, `--profile` or `--tab`), and so that Explorer cannot answer the shortcut's key by
bringing the open window to the front instead. Windows asks such a hook
about every key typed in any program and waits for the answer, so it has a
thread of its own and a busy terminal holds nothing up. The key is a
setting, and
an empty one turns it off:

```ini
[keyboard]
new_window = ctrl+alt+t
```

On a layout where the right Alt is AltGr, Windows spells AltGr+T as
Ctrl+Alt+T too, so the right Alt opens a window as readily as the left
one; pick another key if the layout has a character there.

### A terminal that drops down

One terminal can wait out of sight and come down from the top of the screen
on a key, in any program, and go again on the same key:

```ini
[dropdown]
key = ctrl+alt+d
height = 50
monitor = cursor
hide_on_focus_loss = false
```

There is no such key until one is set. `height` is in percent of the screen
without the taskbar, 10 to 100, and the width is all of it. `monitor` is the
one the pointer is on (`cursor`), the one the window in use is on (`focus`)
or the main one (`primary`), chosen anew each time. `hide_on_focus_loss`
hides it as soon as another program is used; without it, the key brings a
drop-down that is behind to the front, and hides it only from there. Hiding
it gives the keyboard back to the window that had it.

The first press starts it, which takes as long as opening a window, and from
then on it is there: its shells go on while it is hidden. It ends with its
last shell or with `Alt+F4`, and the next press starts a new one. It has tabs
and panes like any window, but no caption, no full screen and no button in
the taskbar, and it neither saves nor restores its tabs and its place.

The listener described above holds the key, so the installer's option has to
be on, or `wbshterm --listen` be running. Without it the drop-down holds the
key itself, but has to be started once with `wbshterm --drop-down`. That
command also shows or hides one that is running, for a shortcut or another
program's key. The listener reads the key from the settings file, not from
`init.lua`. A key on which another program was first does nothing, and is
taken over once that program lets go of it.

## The startup panel

Opening a session prints a screenfetch-style panel: the wbsh logo, who and
where you are, the OS build, uptime, the shell version, CPU, memory,
display, and which theme and font this terminal is using — then the
sixteen palette colours, so a theme shows itself off as the session opens.

Turn it off in the config:

```ini
[startup]
fetch = false
```

The panel is `wbshterm --fetch`, run by the shell rather than drawn by the
terminal: ConPTY owns the screen, so anything the terminal painted itself
would be wiped by the shell's first repaint. wbshterm sets
`WBSH_INIT_COMMAND`, which wbsh runs once its session is up, just after
`.wbshrc`. Run `wbshterm --fetch` yourself any time.

## Making it yours

**Right-click the terminal.** The menu carries the settings people actually
reach for — theme, font, font size, cursor style and blinking, opacity,
padding, the status bar — plus Copy and Paste, and it ticks whatever is
currently set. The
Font entry lists every monospace family installed on the machine; a face
named in the config that is not among them is listed too, so the tick
always has somewhere to go. The last three
entries open the configuration file, the themes folder and `init.lua`, creating
what is not there yet. A choice
applies at once *and* is written back to the config file, so it is still
there tomorrow; the rest of the file, comments included, is left exactly as
you wrote it.

`Ctrl+=` and `Ctrl+-` change the font size from the keyboard, `Ctrl+0`
puts it back.

The first run writes a commented config to
`%APPDATA%\wbshterm\wbshterm.conf` and watches it: save the file and the
terminal picks the change up within a second, no restart. `--config <path>`
points at a different one. A line can end in a comment: a `#` with a blank on
either side of it, outside quotes.

```ini
[font]
family = Cascadia Mono
size = 11
line_height = 1.15
antialias = auto   # or cleartype, grayscale
fallback = Segoe UI Emoji, Microsoft YaHei UI, Segoe UI Symbol

[window]
padding = 10
opacity = 0.95
columns = 100      # the size of a window in cells, until one has been closed
rows = 30
remember = true    # open where the last window was closed, and as large

[cursor]
style = bar        # block, bar or underline
blink = true

[theme]
name = tokyo-night
foreground = #C0CAF5    # anything set here overrides the named theme
```

`antialias = auto` smooths text the way Windows is set to: with ClearType
where that is on, in grayscale otherwise, and it follows the setting when it
changes. ClearType is right at any `opacity` too, since the window is
painted opaque and faded as a whole. A `--snapshot` picture is grayscale
unless the config names `cleartype`.

Nine schemes ship: `catppuccin-mocha` (the default), `tokyo-night`,
`dracula`, `nord`, `gruvbox-dark`, `one-dark`, `solarized-dark`,
`solarized-light`, `vscode-dark`.

### Your own themes

The themes folder holds every shipped theme as a file — `nord.conf`,
`dracula.conf` and the rest — so you can read them, edit them, or copy one
as a starting point. Right-click and choose **Open themes folder…** to get
there.

Editing a theme's file changes that theme, and the terminal picks the change
up within a second like any other setting. Delete a file and the built-in
comes back. Add `midnight.conf` and you have a theme called `midnight`,
listed in the menu beside the others and selectable with `name = midnight`.

A theme file is the same text as the `[theme]` section, so either can be
pasted into the other; a section header in it is ignored. Every key is
optional, and colours written in `wbshterm.conf` still win over the theme
they name.

A theme is nothing but twenty colours — `background`, `foreground`,
`cursor`, `selection`, and `ansi0` through `ansi15` — and every one of them
is a key you can set yourself. `name` picks the starting point; anything you
write alongside it wins, wherever in the section you write it. Leave `name`
out entirely and the twenty keys are yours alone:

```ini
[theme]
background = #11121B
foreground = #C8D0E0
cursor     = #F2CDCD
selection  = #3A3F58
ansi0 = #11121B
ansi1 = #F07178
# ... through ansi15
```

Colours are resolved when a cell is painted, not when the text arrived, so
switching themes recolours what is already on screen rather than only what
comes next.

Previewing a theme needs no window:

```powershell
.\build\wbshterm.exe --snapshot preview.png --config theme.conf --feed "ls --color\r"
```

### Scripting it in Lua

Beside the config file lives `init.lua`, run by an embedded Lua 5.4 after
the file has been read and again whenever it is saved. Right-click and
choose **Edit init.lua…** to open it; the first run writes one that is
all comments, so the whole surface is there to uncomment. A script error
never takes the terminal down: the defaults stand, the first line of the
error shows in red at the right of the status bar, and the whole of it is
in `init.log` next to the script, where `wbshterm.log(...)` also writes.
A script that never finishes cannot hang the window either: `init.lua`
itself is stopped after two seconds, and a handler or key binding still
running after a quarter of a second is stopped and turned off until the
script is next loaded.

Settings come first. `wbshterm.config` holds every section of the config
file under the same names, already filled in from it, and whatever the
script leaves there wins:

```lua
wbshterm.config.font.size = 12
wbshterm.config.theme.name = "nord"
wbshterm.config.theme.ansi[2] = "#FF6B6B"   -- 1-based; ansi[1] is black
wbshterm.config.statusbar.battery = false
```

Then the chrome. A handler is given what the terminal was about to show
and returns what to show instead; returning `nil` keeps the default.

| Event | Given | Returns |
| --- | --- | --- |
| `status_right` | `info`: `cpu`, `memory_used_mb`, `memory_total_mb`, `disk_letter`, `disk_free_gb`, `disk_total_gb`, `battery`, `on_mains`, `user`, `host`, `clock`, `directory`, `tmux`, `panes`, `focused_pane`, `zoomed`, `tabs`, `active_tab`, and `segments`, the default list | a list of segments |
| `status_left` | the same `info` | a list of segments |
| `title` | `info.title` (what the taskbar shows), `info.directory` | a string |
| `fetch` | `rows`, the startup panel's `{ label, value }` list | a list of rows |
| `tick` | `info.time` in seconds, `info.palette` (the theme's colours) | the colours to paint this frame |

A segment is `{ label = "cpu", value = "42%", tint = "red" }` — the label
quiet, the value bright, the tint one of `red`, `green`, `yellow` or
absent — or just a string for the value alone.

```lua
wbshterm.on("status_right", function(info)
    local load = { label = "load", value = info.cpu .. "%" }
    if info.cpu > 85 then load.tint = "red" end
    table.insert(info.segments, 1, load)
    return info.segments
end)

wbshterm.on("title", function(info)
    return info.tmux and "tmux" or info.title
end)
```

A `tick` handler is an animation: registering one starts a clock at
about thirty frames a second, and whatever palette the handler returns is
painted for that frame, over the theme, without touching the config. The
status bar and title are redrawn with every frame too, so a handler for
those can animate as well. Returning `nil` hands the theme back. A sample
with a breathing background, a rainbow cursor and a scanner in the status
bar is in `wbshterm/samples/vfx.lua`.

```lua
wbshterm.on("tick", function(info)
    local pulse = math.floor(128 + 127 * math.sin(info.time * 3))
    return { cursor = string.format("#%02X40%02X", pulse, 255 - pulse) }
end)
```

Key bindings run before the terminal's own shortcuts and before the
shell hears the key, so any of them can be taken over. A binding is
modifiers and one key — `ctrl`, `alt`, `shift`; a letter or digit,
`f1` to `f12`, `enter`, `tab`, `space`, `escape`, `backspace`, `delete`,
`insert`, `home`, `end`, `pageup`, `pagedown` or an arrow. The function
is handed nothing and acts through `wbshterm.actions`:

```lua
wbshterm.bind("ctrl+shift+n", function() wbshterm.actions.new_window() end)
wbshterm.bind("alt+shift+d", function() wbshterm.actions.split("columns") end)
wbshterm.bind("f12", function() wbshterm.actions.theme("dracula") end)
```

| Action | Does |
| --- | --- |
| `new_window()` | Opens another window with the same arguments |
| `copy()`, `paste()`, `copy_last_output()` | What the menu entries do |
| `send(text)` | Types `text` into the shell; end a command with `"\r"` |
| `scroll(lines)` | Scrolls the view up by `lines`, down when negative |
| `font_size(delta)` | Steps the font size; `font_size(0)` puts it back |
| `theme(name)` | Switches theme, and says whether the name was known |
| `copy_mode()` | Copy mode, on or off |
| `search()`, `previous_command()`, `next_command()` | The Ctrl+Shift+F / Ctrl+PageUp / Ctrl+PageDown shortcuts |
| `split("columns"` or `"rows")`, `close_pane()`, `zoom()`, `focus("left"` … `"next")` | The pane commands, without the prefix |
| `open_profile(name)` | Opens a tab with that profile; `false` if there is none |
| `new_tab()`, `duplicate_tab()`, `close_tab()`, `next_tab()`, `previous_tab()` | The tab keys |
| `rename_tab(name)`, `tab_color(name)` | Names the shown tab, `""` for its own name again; colours it `red`, `green`, `yellow`, `blue`, `magenta`, `cyan` or `none` |
| `tab(n)`, `move_tab(delta)` | Shows the nth tab, counting from 1; moves the shown tab along the strip |
| `full_screen()` | The F11 key |
| `reload()` | Re-reads the config and this script |

The standard Lua libraries are all there, and `require` looks in the
script's own folder. Lua is compiled into wbshterm (see `wbshterm/lua`,
MIT); nothing else is installed.

## Text attributes

Bold, dim, italic, reverse, invisible, strikethrough (`CSI 9 m`), overline
(`CSI 53 m`), blinking (`CSI 5 m`) and five shapes of underline, which may
have a colour of their own. Blinking text keeps the cursor's time and stays
steady when Windows is set not to show animations; nothing is repainted for
it while none is in sight.

## Text that is not ASCII

`charwidth.cpp` decides how many cells a character claims — zero for
combining marks, two for CJK, fullwidth forms and emoji — and the grid
keeps a trailing cell for the second half so the shell and the terminal
agree about where the cursor is. Glyphs the main font lacks come from the
`fallback` families, and colour emoji are drawn in colour where the target
supports it.

## What the shell tells the terminal

This is the part a generic terminal cannot do. wbsh emits semantic marks —
OSC 133, which Windows Terminal, VS Code and WezTerm read too — around every
prompt and command, VS Code's OSC 633;E with the command line, and OSC 7
whenever the working directory changes. Terminals that do not know them
ignore them, so wbsh loses nothing elsewhere. The terminal accepts the same
marks as OSC 633, which VS Code's own shell scripts send.

| The shell says | The terminal does |
| --- | --- |
| `OSC 133;A` | Remembers where this prompt began |
| `OSC 133;B` | Remembers where the prompt ends and typing starts |
| `OSC 633;E;<command>` | Remembers the command line, for running it again |
| `OSC 133;C` | Remembers where the command's output began, and when |
| `OSC 133;D;<exit>` | Closes the block and records how it ended, and when |
| `OSC 7;file://…` | Puts the working directory in the title bar |
| `OSC 9;4;<state>;<percent>` | Shows progress on the taskbar button; see [What wants attention](#what-wants-attention) |
| `OSC 9;<text>`, `OSC 777;notify;<title>;<text>`, `OSC 99;…` | Tells the user, when they are looking elsewhere |
| `OSC 1337;pick;…` | Draws the picker as an overlay and answers with the choice |
| `OSC 1337;tmux;attach` | Starts pane mode, the way typing `tmux` does |
| `OSC 1337;clear;scrollback` | Forgets the scrollback; ConPTY drops the `ED 3` that `clear` sends |

That turns a wall of scrollback into a list of commands:

| Action | Binding |
| --- | --- |
| Previous / next command | Ctrl+PageUp, Ctrl+PageDown |
| Copy a command's output | Ctrl+Shift+O, or right-click it → Copy this command's output |
| Select a command's output | Right-click it → Select this command's output |
| Run a command again | Right-click it → Run this command again |
| Copy the last command's output | Right-click → Copy last command output |
| Open a printed path | Ctrl+click `src/main.cpp:42:7`, `main.cpp(42,7)`, `/c/Users/me/x.txt` |

Jumping scrolls a command's prompt to the top of the window, so its output
reads from there down. Copying the output takes exactly that — not the
command line above it, not the prompt below. Ctrl+Shift+O takes the command
whose prompt is at the top of the window when scrolled back, the last one
otherwise; Lua has the same as `copy_command_output()` and
`rerun_command()`. Running a command again needs the shell at a prompt: the
line being typed is cleared and the command goes in as a paste would.

Beside each prompt, in the left margin, a mark shows how the command ended —
green, red, or blue while it still runs — and once a command took longer
than `duration_after_ms` its time, with a failing status, appears at the
right end of its line wherever that end is empty.

A Ctrl+clicked path is read from the shell's directory (OSC 7) and opened
only if it exists: in `editor` at its line when that is set (say
`code -g "{file}:{line}:{column}"`), otherwise with the program Windows
opens it with — except programs and scripts, which are shown in Explorer
rather than run.

```ini
[shell]
marks = true
duration_after_ms = 1000
editor =
restore_session = false
```

With `restore_session` on, a closing window writes its tabs, their names,
profiles and panes and each one's directory to `session.txt` beside the config file, and the
next start lays them out again — splits in pane mode — with the tab that
was shown shown again. Signing out or restarting Windows saves them too.

### What wants attention

A command that ends, a program that rings the bell or one that sends a notice
is only reported where you are not looking: in another tab, or in this window
while another one has the keyboard. The bell makes no sound.

| | Mark on its tab | Flashing taskbar button | Windows notification |
| --- | --- | --- | --- |
| A command ends | green dot, or red square if it failed | after `long_command` seconds | after `long_command` seconds |
| The bell | yellow ring | yes | no |
| A notice (OSC 9, 777 or 99) | yellow ring | yes | yes |

Marks are for tabs in the background and go when the tab is shown; the
taskbar button flashes only while the window has not got the keyboard.
Clicking the notification brings the window and the tab up. Notifications
come at most one every two seconds, and any that come sooner are dropped, so
a program cannot bury you in them.

`OSC 9;4` progress, which some package managers and build tools send, is drawn on the
taskbar button. With several at once an error comes first, then a pause, then
the one least done. It goes when the program takes it down or the command
ends.

```ini
[attention]
mark_tabs = true
flash_taskbar = true
taskbar_progress = true
notifications = true
long_command = 30      # seconds; 0 never tells of a command's end
```

Of `OSC 99` the title, the text, their parts and base64 are read; buttons,
icons and answers to the program are not there. The notifications come from
an icon in the notification area that is there only as long as they are, since
Windows gives toasts only to programs with a Start menu shortcut of their own.

### The picker

Run `fzf` and the list opens as an overlay along the bottom of the window
rather than being painted with escape codes: type to filter, Up/Down or
PageUp/PageDown to move, Enter to choose, Escape to back out. The shell
sends its candidates over and waits; the terminal answers with the line
that was picked, and `fzf` does what it always did with it — `cd` into a
directory, open a file, print anything else.

wbshterm advertises this by setting `WBSHTERM_PICKER=1` for the shell. Run
wbsh anywhere else and the variable is absent, so its own in-console picker
runs exactly as before.

Matching prices every character by what it takes to reach: a run of
adjacent letters earns, a word boundary earns, and a jump over unrelated
text pays for the distance it skipped. Without that price `wbsh` scores as
well spelled out across `Josha_paid/website/index.html` as it does against
`wbsh/src/screen.cpp`, which is how a query ends up looking like it matched
nothing it meant. Typing only narrows, so each keystroke re-scores what
already matched rather than the whole tree; the list itself holds up to
200,000 entries, and the overlay marks the count with a `+` when the shell
offered more than that.

The handover is four sequences:

| Sequence | What it means |
| --- | --- |
| `pick;begin;<prompt>` | A request starts |
| `pick;list;<path>` | The candidates, as a file with one per line |
| `pick;item;<text>` | One candidate — used when no file could be written |
| `pick;end` | The overlay opens |

Each of those shapes works around something ConPTY does. It forwards only a
few kilobytes of a sequence it has no meaning for before dropping the rest,
which truncated any list past roughly 300 entries and lost the `end` that
opens the overlay with it — so a long list travels as a file, and only its
path goes through the console. The request is written to `CONOUT$` rather
than stdout, because in `ls | fzf` stdout is the pipe and the terminal would
never see it; the answer is read back from `CONIN$` for the same reason.
And conhost passes such a sequence on only once something else moves the
screen along, so the request ends with a save and restore of the cursor —
a nudge that leaves nothing on screen.

## The status bar

A bar runs along the bottom of the window, a shade lighter than the grid
with a hairline above it, the way the caption is at the top. On the left,
who and where you are, `user@host`. On the right, what the machine is
doing: CPU load, memory in use over the total, free space on the system
drive, the battery where there is one (a `+` means it is on mains), and
the time. Each reading is a quiet label and a brighter figure, with a
hairline between one reading and the next. A figure changes colour when
it wants looking at: the load goes yellow past 60% and red past 85%, the
drive red under 10 GB free, the battery green on mains and red at 20% or
less. A util that registers a status segment (see the SDK) is shown ahead
of the readings.

The readings are taken every two seconds and the bar is only repainted
when something in it has changed, so it costs nothing while the machine
is idle. The CPU figure is the share of the last interval that was not
idle, the same number Task Manager shows.

Type `tmux` and the bar turns green and takes tmux's own shape: the pane
list on the left, the host and clock on the right, the readings between,
all in black the way tmux paints them (see [Panes](#panes)). Each part of the bar can be turned off, or the
whole of it; the right-click menu toggles it too.

```ini
[statusbar]
enabled = true
cpu = true
memory = true
disk = true         # free space on the system drive
battery = true      # shown only on a machine that has one
clock = true
refresh_ms = 2000   # how often the readings are taken
```

Text in the bar is drawn from the grid font and kept to ASCII, so it never
reaches for a fallback face. When the window is too narrow for both ends,
parts of the right-hand text are dropped from its start, the way tmux
cuts status-right: a util's segments go first, the clock at the far edge
stays.

## Where a window opens

A window opens where the last one was closed, as large, and maximised if
that one was. The place is kept in `window.txt` beside the config file,
and with `remember = false` under `[window]` it is neither read nor
written: every window then has `columns` and `rows` and the position
Windows gives it. Changing `columns` or `rows` overrules the remembered
size, and one closed in full screen is remembered as it was before that.

When the monitor it was on has gone, the window opens on the nearest one
that is left, cut to its size if need be. A window that would cover
another one exactly opens a little below and to the right of it.

## The window's own frame

wbshterm draws its caption rather than letting Windows draw one: a slim bar
in the theme's own colours, the title centred in a proportional face, and
three round lights on the right — zoom, minimise, close, with close
outermost where Windows users reach for it. Hovering the cluster brings up
the marks inside them; pressing one darkens it, and sliding off before
letting go takes the press back. With tabs on, which is the default, the
tabs take the title's place (see [Tabs](#tabs)).

```ini
[titlebar]
custom = true       # false for the ordinary Windows frame
buttons = right     # or left, the way macOS has them
height = 38
```

The caption is a real one: dragging it moves the window, double-clicking
zooms it, Aero Snap works, and right-clicking opens the system menu that a
custom frame would otherwise take away. `Alt+Space` is deliberately *not*
claimed for that menu — readline binds it, and a terminal has no business
taking a key its own shell is already using.

Underneath, `WM_NCCALCSIZE` keeps the whole window as client area, and
`WM_NCHITTEST` hands the edges back so the window still resizes. Maximised,
the frame Windows adds is subtracted again, so the grid lands exactly on
the work area instead of spilling past the screen and over the taskbar.

**Rounded corners depend on the Windows version.** Windows 11 rounds them
itself through `DWMWA_WINDOW_CORNER_PREFERENCE` — antialiased, with the
shadow following the shape. Windows 10 rejects that attribute, so the
corners are cut out of the window instead with a region: the same shape,
but a hard edge rather than a smooth one, and no shadow. The code asks DWM
first and only falls back when it refuses, so a Windows 11 machine gets the
good version without a switch to set.

The same split decides one more thing. `DWMWA_BORDER_COLOR` is Windows 11
only, so on Windows 10 the sliver of frame that would buy a drop shadow is
drawn by DWM in its own accent colour — a bright hairline across the top of
a window with no caption to justify it. There the frame is left alone and
the cut-out corners stand on their own.

## Tabs

A window holds tabs, the way Windows Terminal does. Each is a session of
its own — a shell, or a tree of panes once `tmux` has been typed — and a
strip along the top shows them all: in the window's own caption, between
its edge and the lights, or in a band of its own above the grid under the
ordinary Windows frame. The tab that is shown takes the grid's colour, so
it reads as the top of the terminal beneath it.

| Action | Binding |
| --- | --- |
| New tab | Ctrl+Shift+T or Ctrl+T, or the `+` after the last tab |
| New tab in the shown tab's directory | Ctrl+Shift+D |
| Next / previous tab | Ctrl+Tab, Ctrl+Shift+Tab |
| Go to tab 1 to 9 | Ctrl+Alt+1 … Ctrl+Alt+9 |
| Go to tab 1 to 8, or the last | Ctrl+1 … Ctrl+8, Ctrl+9 |
| Move the tab left / right | Ctrl+Shift+PageUp, Ctrl+Shift+PageDown, or drag it |
| Close the pane, and its tab with the last one | Ctrl+Shift+W |
| Close a tab | Its `×`, or a middle click on it |
| More | Right-click a tab: new, duplicate, close the tabs to its right, close the others |

A tab is named for the folder its shell is in. While a command runs, from
the second it has run for one second, the tab shows the title the program
set, or else the command line with the folder after it. A double click on a
tab renames it, and so do the tab's right-click menu, the prefix and `,` in
pane mode and `wbshterm.actions.rename_tab("api")`: type, then Enter to keep
the name or Esc not to; an empty name goes back to the one above. The menu
also gives a tab one of the theme's six colours, drawn along its top edge
(`tab_color("green")` in `init.lua`). With `restore_session` on, names and
colours come back too.

Tabs shrink as more are opened, down to 48 pixels. Those that do not fit
then are out of sight: the wheel over the strip scrolls it, the arrow after
the `+` lists every tab, and the tab that is shown is always in sight.

The window's title — what the taskbar shows — follows the tab that is
shown. A new tab starts where a new window would; duplicating one is how
to start where you are. The startup panel is not repeated in either.

Every tab is laid out at the window's size and every shell keeps running
while its tab is in the background: its output is read as it arrives, so a
long build in another tab never stalls, but only the tab that is shown is
painted. Switching tabs resizes nothing. Keys held down when the tab
changes are let go in the tab that is left, so a program there is not left
thinking Ctrl is still held.

Pane mode belongs to the window rather than to one tab: once `tmux` has
been typed in any of them, the prefix splits whichever tab is shown, and
the tabs become tmux's windows (see [Panes](#panes)).

On a layout that uses the right Alt as AltGr, the right Alt never switches
tabs: Ctrl+Alt and a digit is the layout's own character there (`~ ˇ ^`
and the rest on a Czech keyboard), so it is typed. The left Ctrl and Alt
switch, and the dead key the layout would have left waiting is spent, so
the next letter typed comes out plain.

Closing the last tab closes the window. Turned off, the caption goes back
to its centred title and the keys go to the shell; a window that already
has more than one tab keeps showing them until only one is left.

```ini
[tabs]
enabled = true
classic_keys = true
confirm_close = true
```

Ctrl+T and Ctrl with a digit are the browser's keys, there for hands that
reach for them. Ctrl+T is the shell's key too — it swaps two characters in
readline — so with `classic_keys` on, the terminal has it first;
`classic_keys = false` hands it back and leaves the Windows Terminal set,
which a shell has no use for. The browser's Ctrl+W is not taken either way:
in a shell it deletes the word before the cursor and in vim it starts the
window commands, so the habit would end the session. A Lua binding on any
of them wins over all of this; `wbshterm.bind("ctrl+w", function()
wbshterm.actions.close_pane() end)` brings that one back.

Closing a pane, a tab or the window while a command runs in it asks first
and names the command; `confirm_close = false` closes at once. The shell's
marks say whether one is running (see [What the shell tells the
terminal](#what-the-shell-tells-the-terminal)), so a shell that sends none
is closed without a question, as is one at its prompt. Holding Ctrl+Shift+W
closes one pane, not one after another. When Windows itself shuts down,
nothing is asked.

## Panes

Type `tmux`. The status bar turns green and starts listing panes, the
prefix key comes alive, and the window starts holding a tree of panes — each with its own shell, grid,
scrollback and selection. Until then `Ctrl-B` is the shell's, which is
the point: it is a line-editing key right up to the moment it is not.

This is the half of tmux a terminal can do better than a multiplexer:
splits, layout and a status bar, drawn by the thing that owns the pixels.
It is not the other half. There is no server, no detach, no reattach, and
nothing that outlives the window. For a session that survives its
terminal, or one on the far side of an SSH connection, run the real tmux
there — this does not replace it and does not pretend to.

| After the prefix | Does |
| --- | --- |
| `%` or `\|` | Split into columns, side by side |
| `"` or `-` | Split into rows, one above the other |
| Arrows, or `h` `j` `k` `l` | Move the focus that way |
| `o` | Focus the next pane |
| `[` | Copy mode |
| `z` | Zoom the focused pane to the window, or put it back |
| `x` | Close the focused pane |
| `c` | Open a tab — tmux's windows are the tabs |
| `n` or `p` | Show the next or the previous tab |
| `0` … `9` | Show a tab, counting from zero as tmux does |
| `&` | Close the shown tab |
| `,` | Rename the shown tab |
| `Ctrl-B` | Send the prefix on to the shell |

Press the prefix, let go, then press the command key — the tmux habit.
A command is read from the *character* a key produces rather than from
the key itself, so `%` and `"` stay on the keycaps that print them on any
layout; the arrows are read from the key, since they print nothing.

A split inherits the focused pane's working directory, which the shell
reports through OSC 7, so a new pane opens where you were rather than at
home. The startup panel is not repeated in it.

The mouse follows the pane under it: clicking focuses, dragging selects
within that pane, and the wheel scrolls whatever the pointer is over
rather than whatever has the focus — reading one pane while another works
is most of the reason to split at all. Dividers drag, and the pointer
turns into a sizing cursor over one.

A program that asks for the mouse gets it: vim, htop, mc, tmux, fzf and Far
see presses only (`CSI ?9h`), clicks (`?1000h`), drags (`?1002h`) or every
movement (`?1003h`) of the left, middle and right buttons and both wheels, as SGR reports
(`?1006h`), UTF-8 (`?1005h`) or classic X10 bytes, and DECRQM answers for
each mode. Hold Shift to get past it: Shift+drag still selects,
Shift+right-click still opens the menu and Shift+wheel still scrolls. On the
alternate screen a program that did not ask for the mouse gets the wheel as
arrow keys (alternate scroll, `?1007`, on unless a program turns it off), so
pagers scroll with it. With nobody asking, the middle button pastes.

```ini
[panes]
prefix = ctrl+b     # ctrl / alt / shift in any order, then one key
divider = 6         # pixels between panes
focus_border = true # outline the focused pane when there is more than one
status = true       # list the panes in the status bar
```

`status = false` leaves the bar as it was before `tmux` was typed: still
there if `[statusbar]` has it on, just without the pane list.

### How `tmux` reaches the terminal

`tmux` is a wbsh builtin, not the real one. wbshterm sets `WBSHTERM_PANES`
in the environment, and the builtin only speaks up when it finds it —
anywhere else it says so and exits non-zero rather than silently doing
nothing. When it does fire it writes `OSC 1337 ; tmux ; attach` to the
console device, the same channel the picker overlay uses, and wbshterm
starts pane mode on the way through its parser.

Only a bare `tmux` is accepted. `tmux split-window`, `tmux attach` and the
rest are refused with a line explaining there is no server, because a
subcommand that silently did nothing would be worse than one that says
why it cannot.

Four things are worth knowing about the shape of this:

**One pseudoconsole per pane.** Each pane is a ConPTY, and each ConPTY
brings its own `OpenConsole.exe` — panes cost more on Windows than they do
on a system with real ptys. Eight of them is fine; eighty is not.

**Resizes are debounced.** Resizing a pseudoconsole makes its child
repaint everything it is showing, so dragging a divider or the window edge
re-lays out and repaints immediately but tells no pty anything until the
pointer settles. This is why a pane's text lags its rectangle for a moment
mid-drag.

**Scrollback is per pane.** The configured in-memory limit applies to each
of them, and each keeps its own history file.

**A split rewraps** the same way a window resize does: the pane's text is
reflowed to its new width, with the part that no longer fits going into
scrollback.

## Scrollback and selection

Lines that scroll off the top are kept for the whole session. The newest
10,000 rows (`[scrollback] lines`) stay in memory; older ones are swapped
out to a temporary file a chunk at a time and read back when you scroll to
them, then let go of again once you return to the bottom or type. The file
is deleted with the session, and `disk_mb` caps how much it may grow before
the oldest history is forgotten. The view addresses history and the live
grid as one coordinate space, so a selection stays on the text it was made
on no matter what arrives afterwards.

| Action | Binding |
| --- | --- |
| Scroll | Wheel, Shift+PageUp/PageDown, Ctrl+Shift+Up/Down, or drag the scrollbar |
| Search the session | Ctrl+Shift+F and type; Enter for older, Shift+Enter for newer, Alt+C for case, Alt+R for expressions, Esc to stop / close |
| Select | Drag, also past the edge; double click for a word, triple for the line; Shift+click up to a point; Alt+drag for a rectangle |
| Select with the keyboard | Ctrl+Shift+M, see [Copy mode](#copy-mode) |
| Copy | Ctrl+Shift+C, Ctrl+Insert |
| Paste | Ctrl+V, Shift+Insert; a picture goes out as Alt+V for the program to fetch |
| Drop files | Their paths are pasted into the pane they land on |
| Open a link | Ctrl+click a URL (`http`, `https`, `ftp`), an OSC 8 hyperlink (`mailto` too) or a printed path |
| Customise | Right-click, or Shift+F10 |
| Font size | Ctrl+=, Ctrl+-, Ctrl+0 |
| Return to the bottom | Type anything |

Search goes along with typing: it shows the newest match above the bottom of
the view, and each letter narrows it down. It covers everything from the
live grid back to the oldest line on disk and matches whole lines, so text
that wrapped across rows is still found. Every match in sight is tinted; the
one the search is at is highlighted as a selection, so Ctrl+Shift+C copies
it. The view moves only when that match is out of sight.

The box counts the matches in the whole session, `3 of 27`, the oldest being
the first, and keeps the count true while output arrives. `…` after the
number means it is still counting; it stops at 100,000 and says `100000+`. A
long search and the count run in the background, the window stays responsive
meanwhile, and Esc stops the search.

Case makes no difference (in any script, not just ASCII) until `Alt+C` turns
the `Aa` switch on. `Alt+R` turns on `.*`: the text is then a POSIX extended
regular expression as in `grep -E`, without back-references, and `^` and `$`
are the ends of the line's text.

Holding Ctrl over a link underlines all of it and shows a hand. A URL is
found in plain text too, also one that wraps over several rows, and without
the full stop, comma or closing bracket after it. A path is underlined when
the file is there; one on a network drive is not looked for until it is
clicked. A path on another computer, `//server/share/...`, is not opened
unless you allow it, because looking a file up there already signs in with
your Windows account:

```ini
[links]
network_paths = false
```

AltGr does not count as Ctrl, and where a program takes the mouse,
Shift comes in as well (Ctrl+Shift+click).

While the search box or the picker is open, no key reaches the shell behind
it. Ctrl+V, Shift+Insert and the menu's Paste put the first line of the
clipboard into the box, without control characters. The window's own keys
for tabs, scrolling, copying and font size still work; Lua bindings and the
pane prefix wait until the box is closed.

A selection dragged past the top or bottom edge scrolls the text, faster the
farther out the pointer is. Shift+click takes everything up to the click into
the selection; with nothing selected it starts at the last click. Where a
program takes the mouse, Shift is needed for any selection, so there a
Shift+drag begins a new one and a Shift+click without a drag extends it.
Alt+drag selects a rectangle, copied as one line per row (Shift+Alt+drag past
a program). Two habits from elsewhere are off until asked for:

```ini
[selection]
copy_on_select = false   # copy as soon as the mouse button is let go
ctrl_c_copies = false    # Ctrl+C copies a selection, and interrupts without one
```

### Copy mode

`Ctrl+Shift+M` (or the prefix and `[` in pane mode, the menu, or
`wbshterm.actions.copy_mode()`) gives the pane a cursor of its own, drawn as
a frame, to select with. It starts at the selection if there is one, such as
a match the search has found, else where the shell's cursor is. Output does
not move the view meanwhile, and no key reaches the shell.

| Key | What it does |
| --- | --- |
| Arrows, `h` `j` `k` `l` | Move by a cell or a row |
| Ctrl+Left / Right, `b` / `w` | By a word |
| Home / End, `0` / `$` | To the start or the end of the row's text |
| PageUp / PageDown | By a page |
| Ctrl+Home / End, `g` / `G` | To the oldest or the newest row |
| Shift with any of the keys above | Select while moving |
| `v` or Space, `V`, `r` or Ctrl+V | Select text, whole lines or a rectangle from here on; again to stop |
| Enter, `y`, Ctrl+C or Ctrl+Shift+C | Copy and leave |
| Esc, `q` | Let go of the selection (Esc only), then leave |

A thin scrollbar sits in each pane's right margin once there is history to
scroll into. It lights up under the pointer, the thumb drags, and a press on
the track jumps there. `clear` (and `Ctrl-L`) discards the scrollback along
with the screen, so scrolling up afterwards finds nothing.

A program can put text on the clipboard with OSC 52. It cannot read the
clipboard back: the terminal ignores that request.

Two behaviours are deliberate. New output does **not** yank the view back
to the bottom while you are reading history — the scroll offset grows by
however many lines arrived, so the text under your eyes stays put — and the
cursor is only painted while its row is on screen.

## Resizing

Text rewraps when the window or a pane changes width. The bundled console
sends nothing at all after a resize: it reflows its own buffer and trusts
the terminal to have done the same, so what the grid lays out is what
stays. The console built into Windows 10 keeps no history and repaints its
whole viewport instead, so the grid is laid out the way that console will
paint it: from the top when the text fits, hanging from the bottom when it
does not, with the rows the console forgets moving into scrollback. That
console never says where a line was wrapped, so the first reflow guesses
from a row filled to its last cell; from then on every row remembers
whether its line goes on, which keeps a drag through many widths from
breaking lines at spaces. The same layout serves both consoles.

One seam remains under the system console: a line whose tail lands on the
console's top row stays split there until more output scrolls that row into
history, at which point the next reflow joins it back together.

## Remaining

**Deep history rewraps by plain chunking.** Lines on disk are stored whole
and cut into rows of the current width when read back, without keeping a
wide character's two cells together at the edge.

## Things learned the hard way

**The child needs `STARTF_USESTDHANDLES` with all three std handles null**
(M0). Without it — and the SDK's own EchoCon sample omits it — the child
inherits *this* process's standard handles on Windows 10 22H2. The failure
is peculiar: the child is genuinely attached to the pseudoconsole, so `mode
con` reports the pty's size, while everything it writes to stdout bypasses
the pty and lands in the host's output. Only explicit `> CON` writes come
back. `--selftest` guards it.

**Queries must be answered.** Full-screen applications send DA1 (`ESC[c`),
DA2 (`ESC[>c`) and DSR/CPR (`ESC[6n`) and change behaviour based on the
reply — or on its absence. `Screen` answers them through a `VtResponder`,
which `Session` implements by writing back into the pty.

**ConPTY output is conhost's rendering, not the application's.** What
arrives on the pipe is regenerated from conhost's own buffer, so an oddity
in the stream is not necessarily a bug in this terminal: vim under ConPTY
emits `ESC[67C` followed by a literal `m`, and every conformant terminal
(this one, Windows Terminal) paints that `m`.

**The pty, not the renderer, is the ceiling on a large dump.** The console
built into Windows 10 hands over about 1.4 KB per millisecond however it is
fed (M0: 989 KB in 634 ms; a 4,000-line transcript in 590 ms, during which
parsing took 33 ms and every frame painted in step). Claude Code's Ctrl+O
reprints its whole transcript, 600 KB for a modest session, and that
trickle was the whole wait. Microsoft's current console, bundled since
then, takes a single 326 KB write in about 30 ms where the old one took
150 to 180. The reader thread only buffers bytes and posts one wake-up at a
time; parsing and painting happen once per drain on the UI thread.

**The two consoles disagree about stray control bytes.** The one built
into Windows 10 stores a C0 byte it has no handling for (SI, SO, ENQ...)
as its OEM glyph, moves its cursor past it, and passes the raw byte on, so
the grid must take a cell too or the relative move it sends next lands a
column short. The bundled console passes the byte through as well but
treats it as xterm does, zero width. `Session` tells the grid which console
is serving, and `Screen` prints the glyph only for the old one.

**The bundled console announces itself.** Its first bytes are `CSI 1 t`,
DA1, `CSI ?1004 h` (focus reports), `CSI ?9001 h` (win32-input-mode) and a
DECAWM toggle; none of them needs an answer beyond DA1, and plain VT input
is still accepted, so the terminal ignores the rest. What follows is far
closer to what the program wrote than the old console's regenerated
stream: no clear, no cursor homing, no per-row erase.

**It asks where the cursor went after a resize.** Since 1.25 the bundled
console sends `CSI 6 n` after every width change and moves its own cursor to
the answer. The window answers as soon as the bytes arrive; an answer that
comes hundreds of milliseconds late lands after the shell has redrawn its
prompt, and the next lines are written over old ones. A test that resizes a
session has to keep draining it.

**A frame arrives in pieces, and painting between them is the flicker.**
A full-screen program such as Claude Code redraws its whole panel at once,
but the pseudoconsole hands it over as several writes a moment apart, and
the default four-kilobyte pipe chops a busy screen into more. Painting
after each piece showed a half-cleared panel for a frame. The pipe is a
megabyte now, the read buffer a quarter of that, and the reader waits a
couple of milliseconds for the rest of a burst before waking the window —
never more than eight, so typing does not lag. A program that asks for
synchronized output (`CSI ?2026h`… `CSI ?2026l`, answered through DECRQM)
is painted only once its frame is closed, with a grace timer so a frame
left open can never freeze the window. Runs of text keep their DirectWrite
layouts between frames, so a repaint draws shaped runs it already has
rather than shaping every row again.

**Backspace is DEL, not BS.** ConPTY follows the xterm convention: 0x7f
is Backspace and 0x08 is Ctrl+Backspace. Windows hands the window 0x08
for a plain press, so passing the character message straight through
arrives at the shell as Ctrl+Backspace and erases a word, or nothing.
Backspace and Delete both have live checks in `--selftest` now.

**Astral characters typed into wbsh came out as U+FFFD twice.** The
pseudoconsole hands each UTF-16 half of an emoji over as a key press and a
release of its own, and wbsh's line editor (fzf, the pager prompt and the
SDK's `terminal_read_key` too) took the record right after the high half
as the low one: the release. They now read on to the key-down that carries
the low half and pass over the releases on the way. `sdk/tests/sdk.ps1`
types an emoji into the line editor and into a util through a
pseudoconsole.

**ConPTY never forwards the alt screen.** `less` and `vim` under a
pseudoconsole never produce `CSI ?1049h`: conhost renders them into its own
main buffer and streams the result, so the switch never crosses the pipe.
The alt screen is implemented and unit-tested here for streams that do use
it, but under ConPTY the behaviour that matters is what `--selftest`
checks — quitting a pager leaves a working prompt and the scrollback that
was there before.

**A resize is not real until the shell sees it.** `ResizePseudoConsole` is
only half of it: wbsh republishes `COLUMNS` when it next draws a prompt, so
a test that resizes and immediately asks reads the old width. The check in
`--selftest` gives it a prompt first.

**A shell that exits does not close the pipe.** ConPTY holds the output
pipe open after the child is gone, so a reader waiting on bytes never learns
the shell quit — the window stayed open on Ctrl-D while `exit` worked, since
that path happened to produce output first. The session now waits on the
child process as well as on its output, and closes the window either way.

## Teardown order

`read()` returns 0 only once the pseudoconsole is closed, and `close()`
releases the handle readers are blocked on. So the sequence is
`endSession()`, then join every reader, then `close()` — which is what
`Session::stop()` does.
