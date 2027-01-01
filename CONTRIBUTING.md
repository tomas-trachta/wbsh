# Contributing to wbsh

Thanks for being here. wbsh is young; the surface area is large and almost
every part has room for improvement, so contributions are genuinely welcome.
This document is the map: how the codebase fits together, the conventions
that keep it readable, and what a PR needs to look like to land.

If anything here is unclear or out of date, that itself is a fixable bug —
open an issue or a PR against this file.

---

## Ground rules

- One feature or fix per PR. Bundle test updates with the change they cover.
- Match the existing style. Tabs (4-column) in every `src/`. `camelCase` functions,
  `PascalCase` types, everything under `namespace wbsh`.
- Don't introduce anonymous namespaces or bare `{ ... }` scope blocks. Use
  `static` for file-local free functions, or a named sub-namespace (e.g.
  `namespace wbsh::detail { ... }`) for grouped helpers.
- Keep functions short. Soft target ≤60 lines, ≤4 levels of nesting; if you
  blow past that, extract a named helper.
- No commented-out code. Delete it; git remembers.

wbsh deliberately reads like C with namespaces: plain functions and
structs, classes only where state demands them, no exceptions (errors are
values — see the "Errors" bullet in the style cheatsheet), no template
metaprogramming. The style cheatsheet below is the project standard;
where it doesn't cover something, match the file you're editing.

---

## Architecture in 5 minutes

The repository holds three products and their tooling:

```
wbsh/        The shell: wbsh.vcxproj, src/, tests/ (golden suite, run-all.sh), stress/
wbshterm/    The terminal: Win32 window, renderer, VT parser, panes; vendored ConPTY;
             tests/, stress/
sdk/         The util SDK: wbshsdk.dll, include/wbshsdk.h, template/, samples/, tests/
installer/   Inno Setup scripts, build.ps1, Windows Terminal profile fragment
tools/       check_style.py (runs before every build), gen_charwidth.py, make_icon.py,
             stress/ (code shared by the two stress suites)
docs/        Command notes, stress-test notes; Doxygen config: `doxygen docs/Doxyfile`
             writes docs/html (not in git; the Pages workflow generates its own)
```

wbsh is a real shell pipeline: source text → tokens → AST → expansion →
execution. Each stage lives in its own translation unit and is exercised
end-to-end by the test suite. Read the files in this order if you want to
get the shape of the codebase:

| Stage | File(s) | What it does |
|---|---|---|
| Lex | `wbsh/src/lexer.cpp/h` | POSIX shell tokenizer. Handles quoting, here-docs, `$(...)`, balanced-paren scanning. Outputs `Token` + structured `WordSegment` lists. |
| Parse | `wbsh/src/parser.cpp/h`, `wbsh/src/ast.h`, `wbsh/src/arena.h` | Recursive-descent parser. Produces a `Node` AST with `Kind`-tagged variants (pipeline, if, for, function, simple command, …). Nodes are bump-allocated from the parser's `Arena` and linked with raw borrow pointers; whoever needs the AST to outlive the parser takes the arena (`Parser::takeArena`, `Executor::adoptArena`). |
| Expand | `wbsh/src/expander.cpp/h` | Parameter / arithmetic / command / glob / brace / tilde expansion. Calls back into the executor via `CommandSubstitutor` for `$(...)`. |
| Execute | `wbsh/src/executor.cpp/h` | Walks the AST. Owns the runtime registries (builtins, functions, aliases, jobs, traps, dirstack, completion specs). Spawns external processes via Win32 `CreateProcess`. Control flow (`break`, `continue`, `return`, `exit`) propagates as a value: a pending `FlowSignal` on the Executor that every frame checks after running a child and the owning frame consumes. |
| Pipelines | `wbsh/src/executor_stages.cpp`, `pipefilter.cpp/h`, `commandio.cpp/h` | Stages that run inside the shell: `pipefilter` lists the carried filters that need nothing of a process and says how a command line would use this one, `executor_stages` runs them on threads with a copied Environment. Because of them a command never touches `stdin`, `stdout` or `stderr`: it uses `cmdIn()`, `cmdOut()` and `cmdErr()`, which are its own on any thread, and keeps no unguarded `static` state. |
| Env | `wbsh/src/environment.cpp/h` | Variables, exports, scopes, array and assoc-array storage. |
| Paths | `wbsh/src/pathconv.cpp/h`, `pathconv_args.cpp` | `/c/Users/...` ↔ `C:\Users\...` translation; applied at the spawn boundary when invoking native Windows `.exe`, by MSYS2's argument rules. |
| Builtins | `wbsh/src/builtins.cpp` | Shell builtins (`cd`, `export`, `declare`, `read`, `trap`, `getopts`, `complete`, …). |
| Coreutils | `wbsh/src/coreutils.cpp` + `coreutils_*.cpp` | Bundled `ls`/`grep`/`sed`/`awk`/`tar`/… Split per family; see "The coreutils split pattern" below. |
| Awk | `wbsh/src/awk.cpp/h`, `awk_lexer.cpp/h`, `awk_parser.cpp`, `awk_internal.h`, `awk_value.cpp`, `awk_regex.cpp/h`, `awk_interp.cpp/h`, `awk_fields.cpp`, `awk_builtins.cpp`, `awk_io.cpp` | Self-contained awk invoked by the `awk` coreutil: `awk.cpp` is the command line, then tokenizer, parser (syntax tree and values in `awk_internal.h`), number / printf formatting, regexes (literal fast path, LRU cache for dynamic ones), and the interpreter split into evaluation, records and fields, builtins, and I/O. |
| bc | `wbsh/src/coreutils_bc.cpp`, `bcnum.cpp/h`, `bc_internal.h`, `bc_lexer.cpp/h`, `bc_parser.cpp`, `bc_interp.cpp`, `bc_output.cpp`, `bc_mathlib.cpp` | GNU-compatible bc: base 10^9 bignum decimals with bc's scale rules, a lazily-reading lexer (interactive input runs line by line), parser to a syntax tree, tree-walking interpreter with dynamic scoping, ibase / obase output with line wrapping, and the `-l` library computed natively with guard digits. |
| jq | `wbsh/src/coreutils_jq.cpp`, `jq_value.cpp/h`, `jq_number.cpp`, `jq_dump.cpp`, `jq_json.cpp/h`, `jq_assemble.cpp`, `jq_input.cpp/h`, `jq_ast.h`, `jq_lexer.cpp/h`, `jq_parser.cpp/h`, `jq_modules.cpp/h`, `jq_prelude.h`, `jq_eval.cpp/h`, `jq_ops.cpp/h`, `jq_paths.cpp`, `jq_natives.h`, `jq_builtins.cpp`, `jq_strings.cpp`, `jq_math.cpp`, `jq_dates.cpp`, `jq_regex*.cpp/h`, `jq_match.cpp` | The `jq` builtin: command line, copy-on-write values that keep a number's text, an incremental JSON reader (whole values or `--stream` events), the filter language's lexer, parser and module loader, an evaluator that hands each result on through a callback, native functions with the rest written in jq itself (`jq_prelude.h`), and a backtracking regex engine with a step limit. |
| curl | `wbsh/src/coreutils_curl.cpp`, `curl_internal.h`, `curl_options.cpp`, `curl_request.cpp`, `curl_support.cpp`, `curl_http.cpp`, `curl_writeout.cpp` | The `curl` builtin: per-URL driver with outputs, retries and cookies; option table and `-K` config files; request bodies (`-d` family, `-F`, `-T`); URL, cookie-jar and header helpers; the WinHTTP transfer with manual redirects, `--max-time` watchdog and Content-Length checks; `--write-out`. Tests run against `wbsh/tests/helpers/httpd.ps1`, a loopback server. |
| Codecs | `wbsh/src/bytestream.cpp/h`, `inflate.cpp/h`, `deflate.cpp/h`, `bzip2.cpp/h`, `xz.cpp/h`, `xz_encoder.cpp/h`, `lzma_encoder.cpp/h` (with `lzma_encoder_internal.h`, `lzma_matchfinder.cpp`, `lzma_prices.cpp`, `lzma_parser.cpp`), `lzo.cpp/h`, `lzop.cpp/h`, `lzw.cpp/h`, `huffman.cpp/h`, `codecs.cpp/h` | DEFLATE both ways, bzip2 both ways, xz / lzma both ways (LZMA/LZMA2 encoder with xz's binary-tree match finder and optimal parser), LZO1X and the lzop format both ways, .Z decoding, the shared length-limited Huffman builder, and `codecs.h`: format detection plus streaming decompress / compress entry points for `tar`, `cpio` and the compressor commands. Everything streams through `bytestream.h` (pull sources, push sinks, the sliding LZ window, a thread-backed source for pull-style consumers), so memory stays bounded whatever the data size. |
| Regex | `wbsh/src/posixregex.h`, `posixregex_internal.h`, `posixregex.cpp`, `posixregex_parse.cpp`, `posixregex_pike.cpp`, `posixregex_dfa.cpp`, `posixregex_backtrack.cpp` | Our own POSIX BRE / ERE / awk regex engine (GNU `\w \s \b \< \>` and back-references included) with leftmost-longest, UTF-8 aware matching. The parser builds a Pike VM program; a lazily built DFA answers "does it match", the Pike VM finds spans and groups, and patterns with back-references go to a backtracker that keeps its stack on the heap. Used by `grep`, `sed`, `awk`, `find -regex`, `nl`, `pgrep` and `[[ =~ ]]`. |
| Literal search | `wbsh/src/strsearch.cpp/h` | Boyer-Moore-Horspool for one needle, Aho-Corasick for many, with ASCII case folding. `grep` runs metachar-free patterns through it and uses it as a required-literal prefilter in front of the regex. |
| Devices | `wbsh/src/devices.cpp/h` | Pipe-backed `/dev/zero`, `/dev/random`, `/dev/urandom`, `/dev/full` for redirections and the coreutils' file opening. |
| Signals | `wbsh/src/signals.cpp/h`, `signalbox.cpp/h`, `executor_traps.cpp` | The Linux signal table `kill`, `trap`, `pkill`, `killall` and `timeout` share; the per-process mailbox (`Local\wbsh-signals-<pid>`: pending bits in shared memory plus an event) other wbsh processes post into; the executor taking pending signals at its safe points (between commands, interruptible `wait` and `sleep`, the wait for a foreground command) and running the trap, ignoring them, or raising the default exit. |
| FIFOs | `wbsh/src/fifo.cpp/h`, `coreutils_fifo.cpp` | The marker file a FIFO is (system attribute, fixed content) and the named pipe its ends meet on, `\\.\pipe\wbsh-fifo-<volume>-<index>`: readers serve it and wait for a writer by peeking, writers wait for a reader, `<>` keeps it open through a thread that copies one writer after another; `mkfifo` and `mknod` on top. Reached from `fopenNative`, redirections, `test`, `ls`, `stat` and `find`. |
| /proc | `wbsh/src/procfs.cpp/h`, `procfs_internal.h`, `procfs_text.cpp` | The read-only `/proc`: path folding and lookup (links inside it followed, ones leading out reported as `Outside` for the caller to reopen), directory listings, opening a file as a pipe its text is written into; and the file texts (CPUID and processor topology, memory, uptime, process status, cmdline, descriptors). Reached from `fopenNative`, redirections, globbing, `test`, `ls` and `readlink`. |
| make | `wbsh/src/make.cpp`, `make_internal.h`, `make_options.cpp`, `make_read.cpp`, `make_assign.cpp`, `make_rule.cpp`, `make_vars.cpp`, `make_expand.cpp`, `make_functions.cpp`, `make_func_control.cpp`, `make_func_system.cpp`, `make_implicit.cpp`, `make_defaults.cpp`, `make_update.cpp`, `make_recipe.cpp`, `make_shell.cpp`, `make_text.cpp`, `make_report.cpp`, `make_dump.cpp`, `make_second.cpp`, `make_jobs.cpp`, `make_jobserver.cpp`, `make_output.cpp` | GNU-compatible make: driver and options, makefile reading (logical lines, conditionals, include), assignments, rule lines, the variable database with target-specific levels, expansion and functions, implicit-rule search, built-in rules and variables, the update algorithm, `.SECONDEXPANSION`, recipe execution, spawning recipe shells through `Executor::spawnWithEnvironment`, and `-j`: updates on fibers that take turns while recipes run, slots shared with recursive makes, and `-O`. |
| vi | `wbsh/src/vi.cpp`, `vi_internal.h`, `vi_terminal.cpp`, `vi_render.cpp`, `vi_buffer.cpp`, `vi_text.cpp`, `vi_motion.cpp`, `vi_normal.cpp`, `vi_insert.cpp`, `vi_ex.cpp`, `vi_ex_files.cpp`, `vi_options.cpp`, `vi_substitute.cpp`, `vi_file.cpp` | Screen editor: entry and key loop; console raw mode and key translation (AltGr) or a byte stream from stdin; wrapped-line layout and VT drawing; one line-splice primitive that records undo and moves marks; character helpers; motions; normal mode and operators; insert / replace mode; ex parsing and line commands; file and session commands; `:set`; `:s` / `:g`; reading and writing files. |
| ed | `wbsh/src/coreutils_ed.cpp`, `ed_internal.h`, `ed_address.cpp`, `ed_buffer.cpp`, `ed_commands.cpp`, `ed_substitute.cpp` | POSIX ed: session loop and options; addresses and ranges; the line buffer (marks follow line identity, undo snapshots, files, shell escapes, `l` listing); command dispatch; `s` and the global commands. |
| file | `wbsh/src/coreutils_file.cpp`, `filemagic.h`, `filemagic.cpp`, `filemagic_exec.cpp`, `filemagic_media.cpp`, `filemagic_text.cpp` | `file`: the command line, then the detection order with archives, compressed data, documents and fonts; executables (PE, MS-DOS, ELF, Mach-O, Java class, wasm); images, audio and video; text encodings, scripts, markup, JSON and PEM. |
| Dates | `wbsh/src/dateparse.cpp/h`, `dateparse_lexer.cpp/h`, `timefmt.cpp/h`, `civiltime.cpp/h`, `timezone.cpp/h` | GNU date strings (`date -d`, `touch -d`): tokens, then the items in any order and their resolution against now; the strftime formatter with the GNU conversions, flags and widths that `date`, `printf %(...)T`, `ls` and `stat` share; calendar arithmetic for years the C runtime refuses, and time zone abbreviations; the zone `TZ` names, as a POSIX rule or a tz-database name. |
| `diff` | `wbsh/src/coreutils_diff.cpp`, `diff_engine.cpp`, `diff_lines.cpp`, `diff_output.cpp`, `diff_internal.h` | Options, files and directories; Myers' algorithm in linear space over line classes, with runs of changes placed as GNU diff places them; what counts as the same line under `-b`, `-i`, `-B` and the like; the output styles. |
| Zip archives | `wbsh/src/zipformat.cpp/h`, `zipentry.cpp/h` | The container (central directory, headers, Zip64, names and times) and packing, unpacking and copying one entry, all on seekable files; `zip` and `unzip` sit on top. |
| Ownership, manuals | `wbsh/src/fileowner.cpp/h`, `man_pages.cpp/h`, `help_topics.cpp/h`, `helpbuiltin.cpp` | The NTFS owner / group SID read and write that `chown`, `chgrp` and `install` share; the whatis line and synopsis table behind `man`, `apropos` and `whatis`; wbsh's own texts on the shell builtins and keywords, and `help` on top of both. |
| Network | `wbsh/src/sockets.cpp/h`, `stream_relay.cpp/h`, `ftp_session.cpp/h` | Winsock plumbing for the network commands (startup, resolve, timed connect, listen / accept, buffered reads; every wait is Ctrl+C aware); `nc`'s bidirectional socket ↔ stdio relay with half-close and idle / quit timers; the FTP control and data protocol shared by `ftp`, `ftpget` and `ftpput`. |
| Pseudoconsole | `wbsh/src/pseudoconsole.cpp/h`, `pty_relay.cpp/h`, `coreutils_script.cpp` | A ConPTY and its pipes (the `conpty.dll` beside `wbsh.exe` first, Windows' own otherwise), started on through `SpawnPlacement::pseudo_console`; the relay that copies its output to stdout and the logs (answering the pseudoconsole's own terminal queries), feeds it console keys in VT input mode or piped lines from a thread, passes Ctrl+C on and follows the console's size; `script` and `unbuffer` on top of it. |
| cron | `wbsh/src/coreutils_cron.cpp`, `cron_schedule.cpp/h`, `cron_time.cpp`, `cron_zone.cpp`, `cron_internal.h`, `cron_store.cpp`, `crond_internal.h`, `cron_daemon.cpp`, `cron_jobs.cpp`, `cron_log.cpp` | `crontab` (and its `--next-runs` test hook); crontab parsing (fields, @keywords, NAME=value, `%`); the pure next-run search over a `CronZone` with cronie's daylight-saving rules; Windows time zones; the crontab directory and atomic replacement; `crond`'s options, PID-file lock, minute loop, @reboot and detached start; job processes (environment, hidden start, output capture); the log. |
| Command substitution capture | `wbsh/src/capturefile.cpp/h`, `capturepipe.cpp/h`, `textpipe.cpp/h` | Where `$(...)` output goes: a reused delete-on-close temp file, or, where the temp directory cannot be written (an AppContainer), a pipe drained by a thread. `openTextPipe` is the same fallback for here-documents, and what `/proc` files are read through. |
| Process substitution | `wbsh/src/procsubst.cpp/h` | The named pipe behind `<(...)` / `>(...)`: a relay thread joins it to the substituted process's anonymous pipe once a client opens it. |
| CLI | `wbsh/src/main.cpp`, `wbsh/src/invocation.cpp/h`, `wbsh/src/startup.cpp/h`, `wbsh/src/script.cpp` | Entry point: UTF-8 argv decoding, bash's command-line grammar (option clusters, `-o`/`-O`, `--ec`), startup options and profile / rc files, the non-interactive run / dump driver. |
| Updating | `wbsh/src/update.cpp/h`, `update_install.cpp/h` | `wbsh update` and the opt-in notice: the latest release's version and checksums, download through the curl builtin; installed copies from the registry, running files moved aside while the installer replaces them. |
| Agent setup | `wbsh/src/agent_setup.cpp/h` | `wbsh setup claude-code`: the copy of wbsh called `bash.exe` in `agents\`, and the one setting in Claude Code's `settings.json` that names it; the installers run `--refresh` and `--undo`. |
| Completion specs | `wbsh/src/completion.cpp/h`, `completion_helpers.cpp` | `complete`, `compgen` and `compopt`, the matches a spec generates, and the helpers of the bash-completion project that tools' own scripts call (`_get_comp_words_by_ref`, `_init_completion`, `_filedir`, `__ltrim_colon_completions`). |
| Tool completions | `wbsh/src/completion_tools.cpp/h`, `completion_options.cpp`, `completion_loader.cpp`, `lineedit_tools.cpp` | Tab after a command without a spec: the carried commands' long options, make targets, ssh hosts, signals and processes; running and keeping the script a tool prints (`gh completion -s bash`); and seeing through variables, aliases and `sudo CMD`. |
| REPL | `wbsh/src/repl.cpp`, `wbsh/src/prompt.cpp/h`, `wbsh/src/lineedit.cpp`, `wbsh/src/lineedit_search.cpp` | Interactive loop: console / VT mode setup, prompt escapes and promptvars expansion, PROMPT_COMMAND, raw-mode line editor (history, completion, `Ctrl-R`, inline predictions). |
| REPL | `wbsh/src/repl.cpp`, `wbsh/src/prompt.cpp/h`, `wbsh/src/lineedit.cpp` | Interactive loop: console / VT mode setup, prompt escapes and promptvars expansion, PROMPT_COMMAND, raw-mode line editor (history, completion, `Ctrl-R`, inline predictions). `promptadvice.cpp/h`: "did you mean", `cdspell`, lost backslashes. |
| fzf | `wbsh/src/fzf.cpp`, `fzf_match.cpp/h`, `fzf_options.cpp/h` | The built-in fuzzy finder: the picker on the console, the search and scoring of fzf's extended syntax, and the options with the `--bash` key bindings. |
| Setup | `wbsh/src/setup.cpp` | Startup environment seeding: registry PATH merge, git / docker install discovery, `WBSH_*` state inheritance from a parent wbsh. |
| Import | `wbsh/src/shellimport.cpp/h` | `wbsh-import`: aliases, exported variables and history of a bash or PowerShell used before, and the hint at the first start. |
| Debug | `wbsh/src/printer.cpp` | Token / AST pretty-printer for the `--tokens` and `--ast` dump modes. |
| Support | `wbsh/src/fnmatch.h`, `wbsh/src/fuzzymatch.cpp/h`, `wbsh/src/numparse.h`, `wbsh/src/optscan.h`, `wbsh/src/regexutil.h`, `wbsh/src/source.h` | Leaf helpers: glob matcher, fuzzy matching, error-as-value numeric parsing, getopt_long-style option scanning, error-as-value regex adapters, source locations. |

Two cross-cutting interfaces are worth knowing about up-front:

- **`Executor` is the runtime root.** Every builtin, every coreutil, every
  completion spec hangs off it. New builtins register themselves through
  `Executor::registerBuiltin(name, fn)`. A `BuiltinFn` is a plain function
  pointer: `int (*)(Executor&, const std::vector<std::string>& argv)`.
- **`CommandSubstitutor` decouples expander from executor.** The Expander
  needs to run `$(...)` bodies, but doesn't want to depend on the full
  Executor surface. It calls `CommandSubstitutor::run(body)`; the Executor
  implements that interface.

---

## The coreutils split pattern

Bundled utilities live in per-family files: `coreutils.cpp` (file /
system utilities plus the shared helpers), `coreutils_text.cpp`, `coreutils_tr.cpp`, `coreutils_tree.cpp` (with `gitignore.cpp/h`), `coreutils_sort.cpp`, `coreutils_xargs.cpp`,
`coreutils_grep.cpp` (with `grep_feed.cpp/h`, which opens the next files ahead of the search), `coreutils_find.cpp`, `coreutils_sed.cpp` (with `sed_escapes.cpp/h`, the characters `\n`, `\x41`, `\cX`, ... name), `coreutils_headtail.cpp`,
`coreutils_filter.cpp`, `coreutils_encoding.cpp`, `coreutils_dump.cpp` (with `hexdump_format.cpp/h`),
`coreutils_hash.cpp`, `coreutils_archive.cpp` (zip), `coreutils_unzip.cpp`, `coreutils_tar.cpp`,
`coreutils_compress.cpp`, `coreutils_cpio.cpp`, `coreutils_ar.cpp`, `coreutils_fileops.cpp`,
`coreutils_dirs.cpp` (mkdir, rmdir), `coreutils_du.cpp` (du, df), `coreutils_ln.cpp`, `coreutils_cmp.cpp`, `coreutils_seq.cpp`,
`coreutils_paths.cpp` (realpath, readlink, basename, dirname), `coreutils_identity.cpp` (whoami, id, groups, hostname, uname, nproc),
`coreutils_date.cpp`, `coreutils_diff.cpp`, `coreutils_patch.cpp`, `coreutils_process.cpp`, `coreutils_ps.cpp`, `coreutils_remove.cpp`, `coreutils_copy.cpp`, `coreutils_system.cpp`,
`coreutils_misc.cpp`, `coreutils_pager.cpp`, `coreutils_bc.cpp`,
`coreutils_curl.cpp`, `coreutils_wget.cpp`, `coreutils_session.cpp` (nohup, setsid, nice,
renice, su, sudo; owns the niceness ↔ priority-class mapping), `coreutils_top.cpp`,
`coreutils_owner.cpp`, `coreutils_install.cpp`, `coreutils_man.cpp`, `coreutils_locale.cpp`,
`coreutils_nc.cpp`, `coreutils_ftp.cpp`, `coreutils_whois.cpp`, `coreutils_httpd.cpp`,
`coreutils_cron.cpp`, `coreutils_script.cpp` (script, unbuffer), `coreutils_fifo.cpp` (mkfifo, mknod), and the larger `make`, `vi`, `ed` and `file` families listed
in the architecture table. Follow the same pattern when
adding a new group:

1. New file `wbsh/src/coreutils_<group>.cpp`. Put its file-local helpers in a
   named sub-namespace: `namespace wbsh::<group>_detail { ... }`. No
   anonymous namespaces.
2. Add one public entry point: `void register<Group>Builtin(Executor&);`
   (or plural if it wires multiple names). Declare it in
   `wbsh/src/coreutils_internal.h` so `registerCoreutils()` can call it.
3. Call your `register…` function from `registerCoreutils()` in
   `coreutils.cpp` and delete the moved code from there.
4. Add the new file to `wbsh/wbsh.vcxproj` (`<ClCompile ... />`) and
   `wbsh/wbsh.vcxproj.filters`.
5. Read the options with `scanOptions` (`optscan.h`), which rejects the ones
   the command does not know. `tests/unknown_options.sh` checks every builtin.
6. Run the full test suite in golden mode before opening the PR.

The same pattern is the plan for `executor.cpp` if it grows further — the
natural split is `executor_redirection.cpp` (fd plumbing) and
`executor_process.cpp` (Win32-specific spawn helpers).

---

## Build

```powershell
& "$env:ProgramFiles\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe" `
    .\wbsh\wbsh.vcxproj -p:Configuration=Release -p:Platform=x64
```

`Debug` works the same way but produces a non-redistributable binary against
the `/MDd` debug runtime. For a release-style PR check, always build
`Release|x64`.

The full release pipeline (binary + portable ZIP + Inno Setup installer):

```powershell
.\installer\build.ps1                  # default version
.\installer\build.ps1 -Version 1.0.8   # explicit
```

You only need to run `build.ps1` when touching the installer, the bundled
runtime DLLs, or the version banner. For day-to-day source edits the raw
MSBuild call is enough.

---

## Tests

The test harness is `wbsh/tests/run-all.sh`. Each `wbsh/tests/*.sh` script is a
hand-written smoke check exercising one slice of behavior — pipelines,
redirection, expansion, control flow, a specific builtin, a specific
coreutil. They run *inside wbsh itself*; if your change breaks the lexer or
the executor badly enough that the harness can't bootstrap, you'll see it.

Three modes, all run from the `wbsh/tests/` directory:

```sh
# Exit-status mode — assert each script exits 0.
../../x64/Release/wbsh.exe -r run-all.sh

# Golden mode — additionally diff combined stdout+stderr against
# wbsh/tests/expected/<name>.out. This is the bar a PR has to clear.
WBSH_GOLDEN=1 ../../x64/Release/wbsh.exe -r run-all.sh

# Record mode — (re)write the expected/ goldens from current output.
# Only run this when you trust the new output and have inspected the diff.
WBSH_RECORD=1 ../../x64/Release/wbsh.exe -r run-all.sh
```

Some tests are non-deterministic by nature (dates, hostnames, mounted-disk
numbers, raw native-cmd output) and are listed in the `NO_GOLDEN` variable
at the top of `run-all.sh`. Add to that list rather than fighting flakes.

**When to add a test:**

- New builtin or coreutil → at least one `wbsh/tests/<name>.sh` covering the
  golden path and one or two edge cases.
- New expansion form / lexer construct → a script that exercises it both
  quoted and unquoted, with at least one whitespace edge case.
- Bug fix → a script that reproduces the bug; it should fail on `main` and
  pass on your branch. (You don't need to commit a failing baseline — just
  make sure your test actually exercises the path.)

Run `WBSH_GOLDEN=1` before opening the PR. If you intentionally changed
output, run `WBSH_RECORD=1`, inspect the diff against the prior goldens,
and commit the updated `expected/*.out` files in the same PR.

CI (`.github/workflows/ci.yml`) builds everything and runs the golden suite
and the SDK checks on every push and pull request, but run it locally first.
The same workflow also runs the difftest comparison against GNU bash 5.3,
bash's own upstream suites (report only) and the perf gate (`bench` job, see
`tools/bench/README.md`).

### Differential tests

The easiest first contribution: add a case to `tools/difftest/cases/<area>/`
that shows wbsh behaving differently from bash. A case is a few lines of bash
that print deterministic output (no paths, PIDs, dates; builtins plus
`cat`/`sort`/`tr`). Check it with
`python -I tools/difftest/run.py --shell <bash> --record ref --filter 'area/name'`
and `--compare ref --diff` under wbsh. See `tools/difftest/README.md`; the
known divergences are in `tools/difftest/FINDINGS.md`. CI fails when the pass
count drops below `tools/difftest/baseline.txt`; raise that number in the PR
that fixes a case.

Where to find divergences worth a case: the real failures listed in
[`docs/compat-ledger.md`](docs/compat-ledger.md) (GNU bash's own test
suites), the corpus snapshots in [`docs/corpus/`](docs/corpus/), and issues
filed with the **Compatibility divergence** template, which already asks for
the script, the wbsh output and the bash output. Turning any of those into a
`tools/difftest/cases/` file is a complete pull request on its own, even
without a fix.

### Upstream suites and the real-world corpus

`tools/bashtests/run.py` runs bash 5.3's `tests/run-*` suites under wbsh
(it downloads and verifies the tarball itself) and `tools/corpus/run.py`
sources oh-my-bash, bash-it, bash-completion, nvm and friends at pinned
commits. Both are slow (10 to 40 minutes); run them before and after a change
to the parser or expander and refresh `docs/compat-ledger.md` or add a
`docs/corpus/<date>-local.md` snapshot when the numbers move. See their
READMEs.

### Benchmarks

`python -I tools/bench/bench.py --shell wbsh=x64/Release/wbsh.exe --shell
"git-bash=C:/Program Files/Git/bin/bash.exe" --runs 30` on an idle machine.
Publish results under `docs/bench/` with the machine description.

---

## Style cheatsheet

The points you'll bump into most often:

- **Includes.** Source file's own header first, blank line, then groups
  (system `<...>` headers, then project `"..."` headers). Alphabetical
  inside each group.
- **Headers.** `#pragma once` (wbsh-wide convention; overrides the standard's
  `#ifndef` guards rule). Self-contained: include what you use.
- **Functions.** ≤60 lines soft, ≤4 nesting levels, ≤5 parameters; bundle
  into a struct if you need more. If a function reads like a long script,
  extract intent-named helpers — see `executor.cpp` / `expander.cpp` for
  the orchestrator+helpers pattern.
- **Switches.** Every `case` ends with `break` / `return` / a `/* fallthrough */`
  comment; always include a `default`.
- **Declarations.** Declare variables at first use, one per line, `const`
  what doesn't change.
- **Vertical whitespace.** A blank line between every function definition
  and after every closing brace that's followed by a same-indent
  statement — steps inside a function are separated by blank lines, not
  comments. Uniform constructs (a switch dispatch, a registration table,
  an argument-parse loop) are one step and stay compact.
- **Comments.** A comment must say something the code cannot: the *why*,
  an invariant, a contract the signature doesn't show, a platform
  workaround, a wire-format field. If a comment is only needed because a
  name is unclear or a function does too much, rename or split instead of
  commenting. In `.cpp` files this means almost no comments at all — the
  whole codebase carries only a handful. Comments that survive this bar
  on public functions / types use Doxygen `/** ... */` or `///` style
  (API docs are generated from `docs/Doxyfile`).
- **No "what" comments.** `i++;  // increment i` is noise. `// MSVC's
  isspace asserts on negative chars, so cast to unsigned char first` is a
  comment.
- **Memory.** Prefer RAII / `std::unique_ptr` / `std::vector` over manual
  `new`/`delete`. The codebase has effectively no raw owning pointers
  outside Win32 handle wrappers. Node-heavy trees (the shell AST, awk's
  Expr/Stmt trees) are bump-allocated from an `Arena` (`wbsh/src/arena.h`):
  nodes hold raw borrow pointers to each other and the arena owns them
  all — keep the arena alive, not the individual nodes. Don't
  heap-allocate AST nodes individually.
- **Errors.** wbsh reports errors as values — no exceptions. Shell control
  flow (`exit`, `return`, `break`, `continue`) is a `FlowSignal` carried on
  the `Executor`; check `flowPending()` after running child nodes and
  consume the signal in the frame that owns the construct. Expansion
  errors are a pending message on the `Expander` (`failed()` /
  `takeError()`). Numeric parsing goes through `numparse.h` (never bare
  `std::stoi`-family calls), filesystem calls use the `std::error_code`
  overloads, and regexes go through `posixregex.h`; `std::regex` is left
  only for `grep -P`, via `regexutil.h` — whose two adapters are the
  single designated exception boundary in the codebase.
  Don't add `try`/`catch`/`throw` anywhere else.

When in doubt, find a recent function in the same file that does something
similar and copy its shape.

### Automated style check

`tools/check_style.py` enforces the mechanically-checkable rules: tab
indentation, trailing whitespace, LF line endings, line length (≤120 hard,
warning at >100), `#pragma once` in headers, no anonymous namespaces,
function bodies ≤60 lines, no use of the process's own `stdout`, `stdin`
or `stderr` in `wbsh/src` (see `commandio.h`).

```sh
python tools/check_style.py                    # check every project's src/
python tools/check_style.py wbsh/src/foo.cpp   # check a specific file
python tools/check_style.py --warnings-as-errors
```

**You must run this before opening a PR.** Errors must be clean; warnings
should be addressed unless they're pre-existing in code your PR didn't
touch. The function-length check is a heuristic — if it misfires on
something that genuinely isn't a function (rare), call it out in the PR
description rather than disabling the rule.

The checker only catches the *mechanical* rules. It cannot tell you whether
your naming is good, whether your helper extraction makes sense, or whether
your comments explain the right things. Those still need a human review.

---

## PR checklist

Before opening the PR:

- [ ] Builds clean as `Release|x64`. No new warnings.
- [ ] `python tools/check_style.py` reports no errors on touched files.
- [ ] `wbsh/tests/run-all.sh` passes.
- [ ] `WBSH_GOLDEN=1 wbsh/tests/run-all.sh` passes (or expected files updated
      with a one-line note in the PR description about what changed).
- [ ] New behavior has at least one test script.
- [ ] No anonymous namespaces, no `{ ... }` scope blocks, no commented-out
      code added.
- [ ] Touched headers still self-contain (try compiling a TU that includes
      only the changed header).
- [ ] Every comment says something the code cannot (why / invariant /
      contract); none restate names or signatures.

PR description should call out:

- What user-visible behavior changes, if any.
- Whether goldens were updated (and why).
- Anything platform-specific (we're Windows-only today, but a PR that
  *could* break on a future Linux port should say so).

---

## Reporting bugs

The issue templates ask for the right things: **Bug report** for crashes,
hangs and wrong behaviour, **Compatibility divergence** when a script prints
something different from GNU bash (paste the script, the wbsh output and the
bash output). Either way, include:

- wbsh version — the output of `wbsh --version`.
- Windows build (`winver`).
- Minimal reproducer: the smallest shell snippet or script that triggers
  the bug. Inline it in the issue rather than attaching a file unless it's
  truly large.
- Expected vs actual output. If the bug is a parse/expansion error, the
  output of `wbsh --tokens <file>` (token dump) and `wbsh --ast <file>`
  (AST dump) is gold.

For crashes, a stack trace from a Debug build (`x64\Debug\wbsh.exe`) is
worth several rounds of guessing.

---

## Areas that especially want help

The roadmap in the README lists the major bets. Smaller things that would
land cleanly today:

- Any real failure in [`docs/compat-ledger.md`](docs/compat-ledger.md): each
  line names the suite and the first difference, and most come with a
  one-line reproducer.
- Test coverage for behavior that currently has none: bc's compound
  assignment / `&&` / `||` / `++`, awk's BEGIN-only no-stdin rule, traps,
  job control.
- The `executor.cpp` split (see above) — pure mechanical refactor,
  well-bounded, a good way to get familiar with the codebase.
- More tools whose completion script wbsh can load by itself: the table is
  in `completion_loader.cpp`.

If you want to take on one of the roadmap items (ConPTY, `Ctrl-Z` job
control), open an issue first so we can align on scope before you sink
time into it.
