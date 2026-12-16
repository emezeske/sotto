#!/usr/bin/env -S uv run --script
"""Builds sotto_tests and runs it through ctest. Arguments after `--` go to
ctest.

Usage:
  uv run scripts/test.py
  uv run scripts/test.py -- -R UtteranceRecognizer

The transcript is written to tmp/test-logs/ and its path printed at the end:
read that file rather than piping this script into grep or tail. Each test
has a five-minute timeout.

Exit status: the build's if it failed, else ctest's.
"""

import io
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
TEST_TIMEOUT_SECONDS = 300


def main(argv: list[str]) -> int:
  if argv[:1] in (["-h"], ["--help"]):
    print(__doc__.strip())
    return 0
  ctest_arguments = argv[argv.index("--") + 1 :] if "--" in argv else []
  build = subprocess.run(
    ["uv", "run", "scripts/build.py", "sotto_tests"], cwd=REPO_ROOT, check=False
  )
  if build.returncode != 0:
    return build.returncode

  # A console or pipe in the ANSI code page cannot show every character a
  # test prints; a strict stdout would end the run and cut the transcript.
  if isinstance(sys.stdout, io.TextIOWrapper):
    sys.stdout.reconfigure(errors="replace")
  log_directory = REPO_ROOT / "tmp/test-logs"
  log_directory.mkdir(parents=True, exist_ok=True)
  log_path = log_directory / time.strftime("test-%Y%m%d-%H%M%S.log")
  command = [
    "ctest",
    "--test-dir",
    "build",
    "--output-on-failure",
    "--timeout",
    str(TEST_TIMEOUT_SECONDS),
    *ctest_arguments,
  ]
  with open(log_path, "w", encoding="utf-8") as log:
    process = subprocess.Popen(
      command,
      cwd=REPO_ROOT,
      stdout=subprocess.PIPE,
      stderr=subprocess.STDOUT,
      text=True,
      encoding="utf-8",
      errors="replace",
    )
    assert process.stdout is not None
    for line in process.stdout:
      sys.stdout.write(line)
      log.write(line)
    code = process.wait()
  print(f"\nTranscript: {log_path}")
  return code


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
