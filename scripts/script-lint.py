#!/usr/bin/env -S uv run --script
"""Lints the repo's Python scripts with ruff check and the ty type checker
(rules in .ruff.toml and ty.toml): the clang-tidy.py of the script tree, with
the same flags.

Usage:
  uv run scripts/script-lint.py scripts/foo.py [more files...]
  uv run scripts/script-lint.py --changed     # new/modified .py
  uv run scripts/script-lint.py --all         # every .py
  uv run scripts/script-lint.py --fix [...]   # apply ruff's safe autofixes

Both tools are fetched through uvx at pinned versions, so a diagnostic seen on
one machine is seen on every machine. ty checks each script against the
packages its own `# /// script` header declares, or against an empty
environment, so nothing that happens to be installed resolves by accident.
"""

import json
import re
import subprocess
import sys
from pathlib import Path

import script_common

PATHSPECS = ["*.py"]

RUFF = ["uvx", "--quiet", "ruff@0.16.2"]
# Warnings fail the check too: ty warns about things like a possibly unbound
# name, which are as real as its errors.
TY = [
  "uvx",
  "--quiet",
  "ty@0.0.84",
  "check",
  "--error-on-warning",
  "--config-file",
  str(script_common.REPO_ROOT / "ty.toml"),
]

# For scripts with no third-party dependencies. Gitignored, like all of tmp/.
EMPTY_ENVIRONMENT = script_common.REPO_ROOT / "tmp/ty-environment"


def environment(script: Path) -> str:
  """The path of the environment script runs in, built if need be."""
  header = re.search(
    r"^# /// script$", script.read_text(encoding="utf-8"), re.MULTILINE
  )
  if not header:
    if not EMPTY_ENVIRONMENT.is_dir():
      subprocess.run(
        ["uv", "venv", "--quiet", str(EMPTY_ENVIRONMENT)], check=True
      )
    return str(EMPTY_ENVIRONMENT)
  result = subprocess.run(
    ["uv", "sync", "--script", str(script), "--output-format", "json"],
    capture_output=True,
    text=True,
    check=False,
  )
  if result.returncode != 0:
    raise script_common.UsageError(
      f"cannot build the environment of {script}:\n{result.stderr}"
    )
  return json.loads(result.stdout)["sync"]["environment"]["path"]


def type_check(files: list[str]) -> int:
  """ty over files, one run per environment and directory, so each script
  resolves its sibling modules the way Python does; the worst exit code."""
  groups: dict[tuple[str, str], list[str]] = {}
  for file in files:
    key = (environment(Path(file)), str(Path(file).parent))
    groups.setdefault(key, []).append(file)
  status = 0
  for (python, directory), group in groups.items():
    command = [*TY, "--python", python, f"--extra-search-path={directory}"]
    status = max(status, script_common.run_tool_on_files(command, group))
  return status


def run(argv: list[str]) -> int:
  mode = {"fix": False}
  files = script_common.select_files(
    argv, __doc__, PATHSPECS, {"--fix": lambda: mode.update(fix=True)}
  )
  if files is None:
    return 0
  if not files:
    print("No files to lint.", file=sys.stderr)
    return 0
  missing = [path for path in files if not Path(path).is_file()]
  if missing:
    raise script_common.UsageError(f"no such file: {', '.join(missing)}")
  command = [*RUFF, "check", *(["--fix"] if mode["fix"] else [])]
  status = script_common.run_tool_on_files(command, files)
  return max(status, type_check(files))


if __name__ == "__main__":
  script_common.main_wrapper(run)
