#!/usr/bin/env -S uv run --script
"""Run the Rust tests with the local speech models and save a transcript.

Usage:
  uv run scripts/test.py
  uv run scripts/test.py -- dictionary

Arguments after -- go to cargo test. The transcript is written to tmp/test-logs/.
"""

import io
import subprocess
import sys
import time

from script_common import REPO_ROOT

from build import cargo_command


def main(arguments: list[str]) -> int:
  if arguments[:1] in (["--help"], ["-h"]):
    print(__doc__.strip())
    return 0
  tests = arguments[1:] if arguments[:1] == ["--"] else arguments
  log_directory = REPO_ROOT / "tmp" / "test-logs"
  log_directory.mkdir(parents=True, exist_ok=True)
  path = log_directory / time.strftime("test-%Y%m%d-%H%M%S.log")
  commands = [cargo_command("test", "--locked", *tests)]
  if not tests:
    commands.append([sys.executable, "scripts/run_test.py"])
  with path.open("w", encoding="utf-8", newline="") as log:
    try:
      for command in commands:
        result = subprocess.run(
          command,
          cwd=REPO_ROOT,
          stdout=log,
          stderr=subprocess.STDOUT,
          timeout=300,
          check=False,
        )
        status = result.returncode
        if status:
          break
    except subprocess.TimeoutExpired:
      log.write("\nTest run exceeded five minutes.\n")
      status = 1
  # Test names and diagnostics can contain Unicode outside the console code page.
  if isinstance(sys.stdout, io.TextIOWrapper):
    sys.stdout.reconfigure(errors="replace")
  print(path.read_text(encoding="utf-8", errors="replace"))
  print(f"Transcript: {path}")
  return status


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
