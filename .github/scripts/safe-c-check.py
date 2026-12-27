#!/usr/bin/env python3
"""Run Safe C / Safe C++ syntax-only checks over a compile_commands.json.

Advisory only: Safe C/C++ findings are reported, and the script exits 0 when
only findings exist. Infrastructure problems (missing tool or source, compiler
crash, timeout) are reported and make the script exit 1.

Usage: safe-c-check.py [compile_commands.json]
"""

import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from collections import Counter, defaultdict

COMPDB = sys.argv[1] if len(sys.argv) > 1 else "_build/compile_commands.json"
BUILD_ROOT = os.path.realpath(os.path.dirname(os.path.abspath(COMPDB)))
SOURCE_ROOT = os.path.dirname(BUILD_ROOT)

LAUNCHERS = {"ccache", "sccache", "distcc", "icecc"}
COMPILERS = {"cc", "gcc", "clang", "c++", "g++", "clang++"}

# Flags added by the build system that are meaningless or harmful with
# -fsyntax-only.
DROP_WITH_ARG = {"-o", "-MQ", "-MF", "-MT", "-std"}
DROP = {"-c", "-MD", "-MMD", "-std"}

DIAG_RE = re.compile(
    r"^(?P<loc>[^:\s][^:]*):(?P<line>\d+):(?P<col>\d+): "
    r"(?P<fatal>fatal )?error: (?P<msg>.*)$"
)
RULE_RE = re.compile(r"\[(SCX?\d+)\]$")

MAX_PRINT_PER_FILE = 10
TIMEOUT_SECONDS = 120


def inside(path: str, root: str) -> bool:
    try:
        return os.path.commonpath([path, root]) == root
    except ValueError:
        return False


def strip_compiler(args: list) -> list:
    """Drop compiler launchers and the compiler itself from argv."""
    while args:
        base = os.path.basename(args[0])
        if base in LAUNCHERS or base in COMPILERS or base.startswith(
            ("gcc-", "g++-", "clang-", "clang++-")
        ):
            args = args[1:]
            continue
        break
    return args


def include_args(inc: str, directory: str) -> list:
    """Keep project/build include dirs as -I, mark external ones as -isystem.

    Safe C/C++ emits thousands of errors in GLib/libc headers otherwise,
    reaching -ferror-limit before analysing any project code.
    """
    if not inc:
        return []
    resolved = os.path.realpath(os.path.join(directory, inc))
    if inside(resolved, SOURCE_ROOT) or inside(resolved, BUILD_ROOT):
        return ["-I" + inc]
    return ["-isystem", resolved]


def checked_argv(entry: dict) -> list:
    if "command" in entry:
        args = shlex.split(entry["command"])
    else:
        args = list(entry["arguments"])

    tool = "safecc" if entry["file"].endswith(".c") else "safec++"

    # -w silences GCC-only warning flags from meson.build, -ferror-limit keeps
    # a finite cap (unlimited errors crash safecc on large generated files).
    out = [
        tool,
        "-fsyntax-only",
        "-fsafe-c-bounds=proven",
        "-w",
        "-ferror-limit=200",
        "-fno-diagnostics-show-option",
    ]
    args = strip_compiler(args)
    i = 0
    while i < len(args):
        arg = args[i]
        if arg in DROP_WITH_ARG:
            i += 2
            continue
        if arg in DROP or arg.split("=")[0] in DROP:
            i += 1
            continue
        if arg.startswith("-fdiagnostics-color"):
            i += 1
            continue
        if arg == "-I":
            if i + 1 < len(args):
                out += include_args(args[i + 1], entry["directory"])
            i += 2
            continue
        if arg.startswith("-I"):
            out += include_args(arg[2:], entry["directory"])
            i += 1
            continue
        out.append(arg)
        i += 1
    return out


def main() -> int:
    try:
        with open(COMPDB) as f:
            entries = json.load(f)
    except (OSError, ValueError) as e:
        print(f"safe-c-check: cannot read {COMPDB}: {e}")
        return 1

    for tool in ("safecc", "safec++"):
        if shutil.which(tool) is None:
            print(f"safe-c-check: {tool} not found on PATH")
            return 1

    # Deduplicate compile entries that differ only by repetition across
    # targets; keep distinct -D/-I variants so target-specific code is checked.
    unique_entries = {}
    variants = 0
    generated = set()
    missing = set()
    for entry in entries:
        source = os.path.realpath(os.path.join(entry["directory"], entry["file"]))
        if inside(source, BUILD_ROOT):
            generated.add(source)
            continue
        if not os.path.isfile(source):
            missing.add(entry["file"])
            continue
        argv = checked_argv(entry)
        variants += 1
        key = (source, tuple(argv[1:]))
        if key not in unique_entries:
            unique_entries[key] = (entry, source, argv)

    infra_errors = 0
    for path in sorted(missing):
        print(f"safe-c-check: missing source file: {path}")
        infra_errors += 1

    seen_diags = set()
    seen_collapsed = set()
    rule_counts = Counter()
    by_source = defaultdict(lambda: {"diags": [], "generated": 0, "external": 0})
    generated_header_total = 0
    external_total = 0

    for entry, source, argv in unique_entries.values():
        try:
            proc = subprocess.run(
                argv,
                cwd=entry["directory"],
                capture_output=True,
                text=True,
                timeout=TIMEOUT_SECONDS,
            )
        except subprocess.TimeoutExpired:
            print(f"safe-c-check: {entry['file']}: timed out")
            infra_errors += 1
            continue
        except OSError as e:
            print(f"safe-c-check: {entry['file']}: cannot run {argv[0]}: {e}")
            infra_errors += 1
            continue

        if proc.returncode < 0 or "clang frontend command failed due to signal" in proc.stderr:
            print(f"safe-c-check: {entry['file']}: analyzer crashed (rc={proc.returncode})")
            infra_errors += 1
            continue

        bucket = by_source[entry["file"]]
        for line in proc.stderr.splitlines():
            m = DIAG_RE.match(line)
            if not m:
                continue
            loc = m.group("loc")
            resolved = os.path.realpath(os.path.join(entry["directory"], loc))
            msg = m.group("msg")
            rm = RULE_RE.search(msg)
            rule = rm.group(1) if rm else "no-rule"
            key = (loc, m.group("line"), m.group("col"), rule, msg)
            # Collapse generated headers and external headers into counts;
            # neither is fixable in the repository's own sources.
            if inside(resolved, BUILD_ROOT) or not inside(resolved, SOURCE_ROOT):
                if key not in seen_collapsed:
                    seen_collapsed.add(key)
                    if inside(resolved, BUILD_ROOT):
                        bucket["generated"] += 1
                        generated_header_total += 1
                    else:
                        bucket["external"] += 1
                        external_total += 1
                continue
            if key in seen_diags:
                continue
            seen_diags.add(key)
            rule_counts[rule] += 1
            bucket["diags"].append(
                f"{loc}:{m.group('line')}:{m.group('col')}: error: {msg}"
            )

    files_with_findings = 0
    total_findings = 0
    truncated = 0
    for name in sorted(by_source):
        bucket = by_source[name]
        diags = bucket["diags"]
        if not diags and not bucket["generated"] and not bucket["external"]:
            continue
        if diags:
            files_with_findings += 1
        total_findings += len(diags)
        print(f"{name}: {len(diags)} finding(s)")
        for diag in diags[:MAX_PRINT_PER_FILE]:
            print(f"  {diag}")
        if len(diags) > MAX_PRINT_PER_FILE:
            hidden = len(diags) - MAX_PRINT_PER_FILE
            truncated += hidden
            print(f"  ... {hidden} more finding(s) omitted")
        if bucket["generated"]:
            print(f"  {bucket['generated']} generated-header error(s) not shown")
        if bucket["external"]:
            print(f"  {bucket['external']} external/header error(s) not shown")

    unique_sources = len({source for _, source, _ in unique_entries.values()})
    print()
    print(
        f"checked {unique_sources} source file(s) in {variants} compile variant(s), "
        f"{len(generated)} generated skipped"
    )
    print(
        f"{files_with_findings} file(s) with {total_findings} unique finding(s)"
        + (f" ({truncated} omitted from report)" if truncated else "")
        + (f", {generated_header_total} generated-header error(s)" if generated_header_total else "")
        + (f", {external_total} external error(s)" if external_total else "")
    )
    if rule_counts:
        top = ", ".join(f"{k}={v}" for k, v in rule_counts.most_common(8))
        print(f"top rules: {top}")
    if infra_errors:
        print(f"infrastructure errors: {infra_errors}")

    return 1 if infra_errors else 0


if __name__ == "__main__":
    sys.exit(main())
