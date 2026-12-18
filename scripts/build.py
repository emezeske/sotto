#!/usr/bin/env -S uv run --script
"""Build Sotto without replacing the running daemon.

Usage:
  uv run scripts/build.py                     # both release binaries
  uv run scripts/build.py sotto-transcribe    # offline recognizer alone

The binaries and speech DLLs live in build/cargo/release. Run scripts/run.py
to install them into build/ and restart the tray application.
"""

import argparse
import os
import subprocess
import sys
from pathlib import Path

from script_common import REPO_ROOT

RELEASE = REPO_ROOT / "build" / "cargo" / "release"


def cargo_command(*arguments: str) -> list[str]:
  # A GUI-launched shell may have an older PATH than rustup's installer.
  rustup_bin = (
    Path(os.environ.get("CARGO_HOME", Path.home() / ".cargo")) / "bin"
  )
  os.environ["PATH"] += os.pathsep + str(rustup_bin)
  return ["cargo", *arguments]


def build(targets: list[str]) -> int:
  options = [flag for name in targets for flag in ("--bin", name)]
  command = cargo_command("build", "--release", "--locked", *options)
  return subprocess.run(command, cwd=REPO_ROOT, check=False).returncode


def main() -> int:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument(
    "targets", nargs="*", choices=["sotto", "sotto-transcribe"]
  )
  return build(parser.parse_args().targets)


if __name__ == "__main__":
  sys.exit(main())
