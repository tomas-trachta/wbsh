# wbsh compared

wbsh against the other ways to get bash on Windows. Every cell says where it
comes from and when:

- **measured**: run by us, on the machine and date given, with the raw data
  committed in this repository;
- **documented**: taken from the project's own package or release page on
  the date given.

"Not measured" means exactly that; it is not a "no".

Machine for every measurement: Windows 10 22H2 (build 19045), AMD Ryzen 7
5800H, 16 GB (see [bench/2027-01-02-local.md](bench/2027-01-02-local.md)).

## Compatibility

| | wbsh | Git Bash | MSYS2 | WSL |
| --- | --- | --- | --- | --- |
| bash it implements | bash 5.2/5.3 behaviour, own implementation (`$BASH_VERSION` 5.2.37). Measured 2027-01-02 | GNU bash 5.3.20 in Git for Windows 2.56.1.2, the current release; 4.4.23 in the older 2.35.1.2. Measured 2027-01-02 | GNU bash 5.3.20 (`bash 5.3.20-3`, documented, [packages.msys2.org](https://packages.msys2.org/packages/bash), 2026-11-13) | the distribution's GNU bash, e.g. 5.2.21 on Ubuntu 24.04 (documented, [packages.ubuntu.com](https://packages.ubuntu.com/noble/bash), 2026-11-13) |
| GNU bash 5.3 upstream suites, byte-identical | 68/86, 18 env-only, no real failures. Measured 2027-01-01 in CI on the code of 1.3.3, [compat-ledger.md](compat-ledger.md) | not measured | not measured | not measured (GNU bash itself) |
| Differential corpus vs GNU bash | 467/470 vs bash 5.3. Measured 2027-01-01 in CI on the code of 1.3.3, [FINDINGS.md](../tools/difftest/FINDINGS.md); CI fails below 400 ([baseline.txt](../tools/difftest/baseline.txt)) | GNU bash | GNU bash | GNU bash |
| Real-world assets sourced cleanly | 969 / 1,034 runs (93.7 %) over 7 pinned assets. Measured 2027-01-02, [corpus snapshot](corpus/2027-01-02-local.md) | 966 / 1,034 runs (93.4 %), same files. Measured 2027-01-02, [corpus snapshot](corpus/2027-01-02-local.md) | not measured | not measured |

## Speed

Same machine, same harness ([tools/bench](../tools/bench/README.md)), median
of the runs in [bench/2027-01-02-local.md](bench/2027-01-02-local.md): wbsh
1.3.3 and Git for Windows 2.56.1.2. MSYS2 was not installed for that run.

| | wbsh | Git Bash | MSYS2 | WSL |
| --- | --- | --- | --- | --- |
| `-c true` startup | 30 ms. Measured 2027-01-02 | 65 ms. Measured 2027-01-02 | not measured | not measured |
| 20k function calls | 171 ms. Measured 2027-01-02 | 184 ms. Measured 2027-01-02 | not measured | not measured |
| 50k arithmetic iterations | 177 ms. Measured 2027-01-02 | 219 ms. Measured 2027-01-02 | not measured | not measured |
| 100 `$(...)` substitutions | 46 ms. Measured 2027-01-02 | 1,330 ms. Measured 2027-01-02 | not measured | not measured |
| `while read` over 5,000 lines | 112 ms. Measured 2027-01-02 | 390 ms. Measured 2027-01-02 | not measured | not measured |
| 25 pipelines of `echo \| tr \| cut` | 45 ms. Measured 2027-01-02 | 1,630 ms. Measured 2027-01-02 | not measured | not measured |
| Process model | no `fork()`: subshells and built-ins run in-process, externals via `CreateProcess` | Cygwin-style `fork()` emulation | Cygwin-style `fork()` emulation | real Linux `fork()` in a VM |

## Footprint and distribution

| | wbsh | Git Bash | MSYS2 | WSL |
| --- | --- | --- | --- | --- |
| Install size | one 5.5 MB `wbsh.exe` (5,533,696 bytes, 1.3.3 x64, measured 2027-01-02) | 440 MB (PortableGit 2.56.1.2, unpacked, measured 2027-01-02) | not measured | a Linux distribution image; not measured |
| winget / scoop | manifests generated per release; scoop installs from this repository, winget pending acceptance (see README) | winget: `Git.Git` (documented) | winget: `MSYS2.MSYS2` (documented) | built into Windows (`wsl --install`) |
| Code-signed installer | no; a SignPath signing step is prepared in `release.yml` but not active ([signing.md](signing.md)) | yes (unverified) | not checked | Microsoft-signed (unverified) |
| ARM64 Windows | ARM64 installers and ZIPs are built in CI (cross-compiled, `windows-arm64` job); not yet run on ARM64 hardware | yes (unverified) | not checked | yes (unverified) |
| `Ctrl-Z` job control on Windows | yes | yes (MinTTY / ConPTY) | yes | yes |
| CI on every push | yes: build, golden suite, difftest vs bash 5.3, upstream suites, perf gate ([ci.yml](../.github/workflows/ci.yml)) | yes | yes | n/a |

Cells marked "unverified", and the Git Bash, MSYS2 and WSL packaging and job-control cells, are
general knowledge about those projects, not checked on a specific date;
treat them as context, not evidence.

## Refreshing this page

Re-run the harnesses (`tools/bench`, `tools/bashtests`, `tools/corpus`),
commit their outputs under `docs/`, and update the cells with the new date.
Another shell is measured the same way: pass its `bash.exe` as `--shell` to
the three harnesses on the same machine and commit the output beside ours.
