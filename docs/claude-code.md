# Using wbsh with Claude Code

On Windows, Claude Code's Bash tool runs its commands through Git Bash's
`bash.exe`. wbsh can take that place.

## Set it up

1. Install wbsh and tick **Install bash.exe and sh.exe shims**. With the
   portable ZIP, copy `wbsh.exe` to a folder of its own under the name
   `bash.exe`.
2. Point Claude Code at the copy, in PowerShell:

   ```powershell
   setx CLAUDE_CODE_GIT_BASH_PATH "$env:LOCALAPPDATA\Programs\wbsh\bin\bash.exe"
   ```

3. Close Claude Code and the terminal it ran in, and start both again. Then ask
   it to run `echo $WBSH_VERSION`: a version number means it is on wbsh, an
   empty line that it is still on Git Bash.

To go back, delete the variable:

```powershell
[Environment]::SetEnvironmentVariable('CLAUDE_CODE_GIT_BASH_PATH', $null, 'User')
```

## What changes

**Long commands arrive whole.** Git Bash keeps the first 8,186 characters of a
`-c` command and drops the rest. The tool wraps each command before it sends
it, so the command itself has a little less room. wbsh takes whatever Windows
can pass, 32,767 characters for the whole command line.

**Backslashes arrive as written.** Git Bash turns every pair of backslashes in
a `-c` command into one, inside single quotes and here-documents too, which
damages regular expressions, Windows paths and escaped strings.

| Passed with `-c` | wbsh | Git Bash |
| --- | --- | --- |
| a command of 8,186 characters | runs | runs |
| a command of 8,187 characters | runs | cut, usually a syntax error |
| a command of 32,000 characters | runs | cut |
| runs of 1, 2, 3, 4 backslashes | 1, 2, 3, 4 | 1, 1, 2, 2 |

Measured on 2026-12-26 with Git for Windows 2.56.1.2 (bash 5.3.20) and 2.35.1
(bash 4.4.23), which behave the same. Users have reported both to Claude Code:
[#102533](https://github.com/anthropics/claude-code/issues/102533) and
[#110308](https://github.com/anthropics/claude-code/issues/110308).

**Commands start sooner.** `bash -c true` takes about half as long as in Git
Bash ([benchmark](bench/2026-11-14-local.md)), and `$(...)` needs no `fork()`
emulation.

## What to know

- A login shell reads `~/.wbsh_profile`, not `~/.bash_profile`. `~/.bashrc` is
  still read, because Claude Code sources it itself; guard lines meant for Git
  Bash only with `[ -z "$WBSH_VERSION" ]`.
- Programs that Git Bash brings along, such as `perl` and `openssl`, are found
  while Git for Windows is installed. wbsh does not contain them.
- The way Claude Code starts its shell is rebuilt and tested on every change
  ([what is checked](agents.md#what-the-harness-checks)). The program itself is
  not part of that test, so a new version may do something new; please
  [report it](https://github.com/tomas-trachta/wbsh/issues).
