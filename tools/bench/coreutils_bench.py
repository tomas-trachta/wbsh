#!/usr/bin/env python3
"""
Times wbsh's built-in commands against Microsoft's Coreutils for Windows.

Usage:
    python -I tools/bench/coreutils_bench.py --wbsh x64/Release/wbsh.exe
    python -I tools/bench/coreutils_bench.py --wbsh x64/Release/wbsh.exe --install

One running wbsh calls both tools and times them; --fresh-process starts a
process for every command instead, wbsh included.

Microsoft's binary comes from --microsoft, Program Files or PATH; --install
gets it with winget when there is none. See README.md, "Against Microsoft's
Coreutils".

Exit status: 0, 1 when a wbsh command failed or --max-ratio was exceeded,
2 when Microsoft's Coreutils cannot be found.
"""

from __future__ import annotations

import argparse
import fnmatch
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from bench import (  # noqa: E402
    Measurement, creation_flags, format_ms, lower_own_priority, machine_description, record, rotated,
)

WINGET_ID = "Microsoft.Coreutils"
TEXT_LINES = 200_000
TREE_DIRECTORIES = 40
TREE_FILES = 50
SMALL_RUNS = 40
CLOCK_STEP = 1e-6
SESSION_SCRIPT = "session.sh"
SESSION_PRELUDE = """\
time_one() {
    local started finished status

    started=$EPOCHREALTIME
    "$1" > /dev/null 2>&1
    status=$?
    finished=$EPOCHREALTIME

    echo "$1 $status $((${finished/./} - ${started/./}))"
}

"""
WORDS = "alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu".split()


@dataclass
class Case:
    name: str
    arguments: list[str]
    stdin: str | None = None
    compare: bool = True


@dataclass
class Tool:
    name: str
    path: str


SMALL_CASE = Case("small-files-loop", f"{SMALL_RUNS} x wc -l small.txt, from a wbsh script".split())


def build_cases() -> list[Case]:
    return [
        Case("no-op", ["true"]),
        Case("cat", ["cat", "text.txt"]),
        Case("wc", ["wc", "text.txt"]),
        Case("wc-lines", ["wc", "-l", "text.txt"]),
        Case("head", ["head", "-n", "100000", "text.txt"]),
        Case("tail", ["tail", "-n", "100000", "text.txt"]),
        Case("tac", ["tac", "text.txt"]),
        Case("nl", ["nl", "text.txt"]),
        Case("cut", ["cut", "-d", " ", "-f", "2,3", "text.txt"]),
        Case("tr", ["tr", "a-z", "A-Z"], stdin="text.txt"),
        Case("fold", ["fold", "-w", "20", "text.txt"]),
        Case("paste", ["paste", "text.txt", "numbers.txt"]),
        Case("sort", ["sort", "text.txt"]),
        Case("sort-numeric", ["sort", "-n", "numbers.txt"]),
        Case("uniq", ["uniq", "-c", "sorted.txt"]),
        Case("comm", ["comm", "-12", "sorted.txt", "sorted.txt"]),
        Case("grep-fixed", ["grep", "-F", "kappa lambda", "text.txt"]),
        Case("grep-regex", ["grep", "-E", "^(alpha|beta) .*[0-9]{3}$", "text.txt"]),
        Case("md5sum", ["md5sum", "text.txt"]),
        Case("sha256sum", ["sha256sum", "text.txt"]),
        Case("base64", ["base64", "text.txt"]),
        Case("od", ["od", "-A", "d", "-t", "x1", "small.bin"]),
        Case("seq", ["seq", "1", "500000"]),
        Case("ls", ["ls", "-R", "tree"]),
        Case("ls-long", ["ls", "-lR", "tree"], compare=False),
        Case("find", ["find", "tree", "-name", "*7.txt"]),
        Case("du", ["du", "-s", "tree"], compare=False),
        Case("cp", ["cp", "text.txt", "copy.txt"]),
        SMALL_CASE,
    ]


def text_line(source: random.Random, number: int) -> str:
    return " ".join(source.choices(WORDS, k=6)) + f" {number}\n"


def write_lines(path: Path, lines: list[str]) -> None:
    path.write_bytes("".join(lines).encode("ascii"))


def write_tree(root: Path) -> None:
    for directory in range(TREE_DIRECTORIES):
        folder = root / f"dir{directory:02}"
        folder.mkdir(parents=True)
        for number in range(TREE_FILES):
            (folder / f"file{number:02}.txt").write_bytes(b"x" * number)


def prepare_inputs(workdir: Path) -> None:
    source = random.Random(1)
    lines = [text_line(source, number) for number in range(TEXT_LINES)]
    numbers = [f"{source.randrange(10 ** 9)}\n" for _ in range(TEXT_LINES)]

    write_lines(workdir / "text.txt", lines)
    write_lines(workdir / "numbers.txt", numbers)
    write_lines(workdir / "sorted.txt", sorted(line[:12].strip() + "\n" for line in lines))
    write_lines(workdir / "small.txt", lines[:20])
    (workdir / "small.bin").write_bytes(source.randbytes(1_000_000))
    write_tree(workdir / "tree")


def quoted(argument: str) -> str:
    return "'" + argument.replace("'", "'\\''") + "'"


def displayed(argument: str) -> str:
    return quoted(argument) if set(argument) & set(" *()|$") else argument


def shell_command(tool: Tool, case: Case) -> str:
    program = [] if tool.name == "wbsh" else [tool.path.replace("\\", "/")]
    if case.name == SMALL_CASE.name:
        call = " ".join(quoted(word) for word in [*program, "wc", "-l", "small.txt"])
        return f"for ((i = 0; i < {SMALL_RUNS}; i++)); do {call}; done"
    return " ".join(quoted(word) for word in [*program, *case.arguments])


def command_line(wbsh: Tool, tool: Tool, case: Case) -> list[str]:
    if tool is wbsh or case.name == SMALL_CASE.name:
        return [wbsh.path, "-c", shell_command(tool, case)]
    return [tool.path, *case.arguments]


def run(command: list[str], workdir: Path, stdin: str | None, output, options):
    environment = {**os.environ, "LC_ALL": "C"}
    environment.pop("WBSH_INIT_COMMAND", None)
    source = open(workdir / stdin, "rb") if stdin else subprocess.DEVNULL
    try:
        return subprocess.run(
            command, cwd=workdir, stdin=source, stdout=output, stderr=subprocess.DEVNULL,
            env=environment, creationflags=creation_flags(options.low_priority),
        )
    finally:
        if stdin:
            source.close()


def time_once(command: list[str], workdir: Path, stdin: str | None, options) -> float | None:
    started = time.perf_counter()
    completed = run(command, workdir, stdin, subprocess.DEVNULL, options)
    elapsed = time.perf_counter() - started
    return elapsed if completed.returncode == 0 else None


def comparable(output: bytes) -> list[bytes]:
    lines = output.replace(b"\r\n", b"\n").replace(b"\\", b"/").split(b"\n")
    return sorted(b" ".join(line.replace(b" *", b" ").split()) for line in lines)


def outputs_agree(commands: list[list[str]], case: Case, workdir: Path, options) -> bool:
    first, second = (
        comparable(run(command, workdir, case.stdin, subprocess.PIPE, options).stdout) for command in commands
    )
    return first == second


def measure_fresh(case: Case, tools: list[Tool], workdir: Path, options) -> list[Measurement]:
    results = [Measurement(tool.name, case.name) for tool in tools]
    pairs = [(command_line(tools[0], tool, case), result) for tool, result in zip(tools, results)]
    for number in range(options.warmup + options.runs):
        for command, result in rotated(pairs, number):
            elapsed = time_once(command, workdir, case.stdin, options)
            if number >= options.warmup:
                record(result, elapsed)
    return results


def session_script(case: Case, tools: list[Tool], rounds: int) -> str:
    functions = [
        f"{tool.name}() {{ {shell_command(tool, case)}; }} < {case.stdin or '/dev/null'}\n" for tool in tools
    ]
    calls = [f"time_one {tool.name}\n" for number in range(rounds) for tool in rotated(tools, number)]
    return "".join([*functions, *calls])


def record_session(output: str, results: list[Measurement], warmup: int) -> None:
    lines = [line.split() for line in output.splitlines()]
    for result in results:
        timed = [(status, elapsed) for name, status, elapsed in lines if name == result.shell]
        for status, elapsed in timed[warmup:]:
            record(result, int(elapsed) / 1_000_000 if status == "0" else None)


def measure_in_session(case: Case, tools: list[Tool], workdir: Path, options) -> list[Measurement]:
    results = [Measurement(tool.name, case.name) for tool in tools]
    script = SESSION_PRELUDE + session_script(case, tools, options.warmup + options.runs)
    (workdir / SESSION_SCRIPT).write_bytes(script.encode("utf-8"))

    completed = run([tools[0].path, SESSION_SCRIPT], workdir, None, subprocess.PIPE, options)
    record_session(completed.stdout.decode("utf-8"), results, options.warmup)
    return results


def result_row(case: Case, stats: list[dict], agree: bool) -> dict:
    ours, theirs = stats
    timed = ours["runs"] and theirs["runs"]
    return {
        "case": case.name,
        "command": " ".join(displayed(argument) for argument in case.arguments),
        "wbsh": ours,
        "microsoft": theirs,
        "ratio": max(ours["p50"], CLOCK_STEP) / max(theirs["p50"], CLOCK_STEP) if timed else None,
        "same_output": agree if case.compare else None,
    }


def measure_case(case: Case, tools: list[Tool], workdir: Path, options) -> dict:
    commands = [command_line(tools[0], tool, case) for tool in tools]
    agree = not case.compare or outputs_agree(commands, case, workdir, options)

    measure = measure_fresh if options.fresh_process else measure_in_session
    stats = [result.stats() for result in measure(case, tools, workdir, options)]
    print(f"{case.name} done", file=sys.stderr)
    return result_row(case, stats, agree)


def measure_all(tools: list[Tool], cases: list[Case], options) -> list[dict]:
    with tempfile.TemporaryDirectory(prefix="wbsh-coreutils-") as directory:
        workdir = Path(directory)
        prepare_inputs(workdir)
        return [measure_case(case, tools, workdir, options) for case in cases]


def selected(name: str, options) -> bool:
    return not options.filter or any(fnmatch.fnmatch(name, pattern) for pattern in options.filter)


def speed_in_words(ratio: float) -> str:
    if 0.95 <= ratio <= 1.05:
        return "about the same"
    factor = 1 / ratio if ratio < 1 else ratio
    amount = f"{factor:.1f}" if factor < 100 else f"{factor:.0f}"
    return f"{amount}x faster" if ratio < 1 else f"{amount}x slower"


def verdict(row: dict) -> str:
    if row["ratio"] is None:
        return "failed"
    speed = speed_in_words(row["ratio"])
    return speed if row["same_output"] is not False else f"{speed}, output differs"


def format_time(seconds: float) -> str:
    return f"{seconds * 1_000_000:.0f} µs" if seconds < 0.0001 else format_ms(seconds)


def time_cell(stats: dict) -> str:
    if not stats["runs"]:
        return f"failed ({stats['failures']} runs)"
    return f"{format_time(stats['p50'])} <sub>p90 {format_time(stats['p90'])}</sub>"


def markdown_report(rows: list[dict], microsoft_version: str, options) -> str:
    machine = machine_description()
    protocol = "each command in a new process" if options.fresh_process else "called from one running wbsh"
    lines = [
        "## wbsh against Microsoft Coreutils", "",
        f"{machine.get('cpu', '?')}, {machine['os']}; {microsoft_version}; "
        f"median of {options.runs} runs, {protocol}.", "",
        "| case | command | wbsh | Microsoft | wbsh is |", "| --- | --- | ---: | ---: | --- |",
    ]
    for row in rows:
        command = row["command"].replace("|", "\\|")
        lines.append(
            f"| {row['case']} | `{command}` | {time_cell(row['wbsh'])} "
            f"| {time_cell(row['microsoft'])} | {verdict(row)} |"
        )
    return "\n".join(lines) + "\n"


def installed_binary() -> str | None:
    for variable in ("ProgramW6432", "ProgramFiles", "LOCALAPPDATA"):
        base = os.environ.get(variable)
        candidate = Path(base) / "coreutils" / "coreutils.exe" if base else None
        if candidate and candidate.is_file():
            return str(candidate)
    return shutil.which("coreutils.exe")


def install_with_winget() -> None:
    subprocess.run(
        ["winget", "install", "--exact", "--id", WINGET_ID, "--source", "winget", "--silent",
         "--accept-package-agreements", "--accept-source-agreements"],
        check=False,
    )


def locate_microsoft(options) -> str | None:
    found = options.microsoft or installed_binary()
    if not found and options.install:
        install_with_winget()
        found = installed_binary()
    return found


def version_of(microsoft: str) -> str:
    completed = subprocess.run([microsoft, "--version"], capture_output=True, stdin=subprocess.DEVNULL)
    lines = completed.stdout.decode("utf-8", errors="replace").splitlines()
    return lines[0].strip() if lines else "unknown version"


def failures(rows: list[dict], options) -> list[str]:
    problems = [f"{row['case']}: wbsh failed" for row in rows
                if row["wbsh"]["failures"] or not row["wbsh"]["runs"]]
    if options.max_ratio:
        problems += [
            f"{row['case']}: {row['ratio']:.2f}x Microsoft's time, limit {options.max_ratio}"
            for row in rows if row["ratio"] and row["ratio"] > options.max_ratio
        ]
    return problems


def write_reports(rows: list[dict], microsoft: str, options) -> None:
    version = version_of(microsoft)
    report = markdown_report(rows, version, options)
    print(report)
    if options.markdown:
        Path(options.markdown).write_text(report, encoding="utf-8")
    if options.json:
        document = {"machine": machine_description(), "microsoft": version, "runs": options.runs,
                    "fresh_process": options.fresh_process, "cases": rows}
        Path(options.json).write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")


def parse_arguments(argv: list[str]) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Time wbsh's commands against Microsoft Coreutils.")
    parser.add_argument("--wbsh", required=True, help="the wbsh.exe to time")
    parser.add_argument("--microsoft", metavar="PATH", help="Microsoft's coreutils.exe")
    parser.add_argument("--install", action="store_true",
                        help="install it with winget when missing (needs administrator rights, changes PATH)")
    parser.add_argument("--runs", type=int, default=5, help="timed runs per case and tool")
    parser.add_argument("--warmup", type=int, default=1, help="untimed runs per case and tool first")
    parser.add_argument("--fresh-process", action="store_true",
                        help="start wbsh anew for every command instead of calling both tools from one wbsh")
    parser.add_argument("--filter", action="append", default=[], help="glob on case names, repeatable")
    parser.add_argument("--max-ratio", type=float, metavar="N",
                        help="fail when wbsh takes more than N times Microsoft's time")
    parser.add_argument("--markdown", metavar="FILE", help="write the table")
    parser.add_argument("--json", metavar="FILE", help="write the statistics")
    parser.add_argument("--low-priority", action="store_true", help="run below normal priority")
    return parser.parse_args(argv)


def main(argv: list[str]) -> int:
    options = parse_arguments(argv)
    microsoft = locate_microsoft(options)
    if not microsoft:
        print(f"Microsoft Coreutils not found: winget install {WINGET_ID}, or pass --install or --microsoft PATH",
              file=sys.stderr)
        return 2

    if options.low_priority:
        lower_own_priority()
    tools = [Tool("wbsh", str(Path(options.wbsh).resolve())), Tool("microsoft", str(Path(microsoft).resolve()))]
    cases = [case for case in build_cases() if selected(case.name, options)]

    rows = measure_all(tools, cases, options)
    write_reports(rows, microsoft, options)

    problems = failures(rows, options)
    for problem in problems:
        print(problem, file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
