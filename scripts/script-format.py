#!/usr/bin/env -S uv run --script
"""Formats the repo's Python scripts with ruff (settings in .ruff.toml): the
clang-format.py of the script tree, with the same flags.

Usage:
  uv run scripts/script-format.py scripts/foo.py [more files...]
  uv run scripts/script-format.py --changed      # new/modified .py
  uv run scripts/script-format.py --all          # every .py
  uv run scripts/script-format.py --check [...]  # report, do not modify

ruff is fetched through uvx at a pinned version: a formatter that updates
itself would reformat the whole tree the next time anyone ran it.
"""

import sys

import script_common

PATHSPECS = ["*.py"]
RUFF = ["uvx", "--quiet", "ruff@0.16.2"]


def run(argv: list[str]) -> int:
  mode = {"check": False}
  files = script_common.select_files(
    argv, __doc__, PATHSPECS, {"--check": lambda: mode.update(check=True)}
  )
  if files is None:
    return 0
  if not files:
    print("No files to format.", file=sys.stderr)
    return 0
  command = [*RUFF, "format", *(["--check"] if mode["check"] else [])]
  return script_common.run_tool_on_files(command, files)


if __name__ == "__main__":
  script_common.main_wrapper(run)
