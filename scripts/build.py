#!/usr/bin/env -S uv run --script
"""The only supported way to build. Configures build/ on first use, then
builds the given targets (no arguments: all of them).

Usage:
  uv run scripts/build.py                       # everything
  uv run scripts/build.py sotto sotto_tests     # named targets

It sets up the MSVC environment (vcvarsall) first: without it cmake and ninja
cannot find the compiler. The build is Ninja, RelWithDebInfo, and writes
build/compile_commands.json for clangd.

Exit status: the build's.
"""

import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]


def main(argv: list[str]) -> int:
  if argv[:1] in (["-h"], ["--help"]):
    print(__doc__.strip())
    return 0
  # build.bat exists to run vcvarsall and then cmake in one cmd.exe, so the
  # environment vcvarsall sets reaches the build.
  return subprocess.run(
    ["cmd.exe", "/c", "scripts\\build.bat", *argv], cwd=REPO_ROOT, check=False
  ).returncode


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
