"""Shared plumbing for the lint and format wrappers. Imported, never run.

Turning `--changed` / `--all` into a file list is the same problem for every
wrapper, so it lives here once; each wrapper passes git pathspecs for its own
scope.
"""

import os
import shutil
import subprocess
import sys
from collections.abc import Callable, Sequence
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]

# Files per tool invocation: a Windows command line tops out at 32767
# characters.
FILES_PER_BATCH = 200


class UsageError(Exception):
  """Bad usage or a missing tool: the wrapper exits 2."""


def _git_paths(*args: str) -> list[str]:
  """The paths a git listing command prints. `-z` leaves them unquoted;
  without it git quotes any path with a non-ASCII byte in it."""
  result = subprocess.run(
    ["git", *args[:1], "-z", *args[1:]],
    cwd=REPO_ROOT,
    capture_output=True,
    check=False,
  )
  if result.returncode != 0:
    stderr = result.stderr.decode("utf-8", "replace").strip()
    raise UsageError(f"git {args[0]} failed: {stderr}")
  return [path for path in result.stdout.decode("utf-8").split("\0") if path]


def changed_files(pathspecs: list[str]) -> list[str]:
  """Paths matching pathspecs that are new or modified relative to HEAD.

  The tools read the working tree, so this diffs it against HEAD rather than
  the index. `--diff-filter=d` drops deleted paths, and `ls-files --others`
  adds new files not yet staged, which git diff cannot see. In a repository
  with no commits yet, every file counts as changed.
  """
  untracked = _git_paths(
    "ls-files", "--others", "--exclude-standard", "--", *pathspecs
  )
  has_head = (
    subprocess.run(
      ["git", "rev-parse", "--verify", "--quiet", "HEAD"],
      cwd=REPO_ROOT,
      capture_output=True,
      check=False,
    ).returncode
    == 0
  )
  if not has_head:
    return sorted(set(untracked) | set(all_files(pathspecs)))
  changed = _git_paths(
    "diff", "--name-only", "--diff-filter=d", "HEAD", "--", *pathspecs
  )
  return sorted(set(changed) | set(untracked))


def all_files(pathspecs: list[str]) -> list[str]:
  """Every tracked or new-but-untracked path matching pathspecs that exists
  on disk. git rather than a directory walk, so ignored build output is never
  picked up."""
  listed = _git_paths(
    "ls-files", "--cached", "--others", "--exclude-standard", "--", *pathspecs
  )
  return sorted({path for path in listed if (REPO_ROOT / path).is_file()})


def select_files(
  argv: list[str],
  docstring: str,
  pathspecs: list[str],
  flags: dict[str, Callable[[], None]],
) -> list[str] | None:
  """Parses the wrappers' shared command line: file paths, --changed, --all,
  --help, and each wrapper's own flags (called when seen).

  Returns the de-duplicated files in first-seen order, or None once help has
  been printed. No arguments at all is bad usage: a bare run that printed
  help and succeeded would read as "checked, clean".
  """
  if not argv:
    print(docstring.strip(), file=sys.stderr)
    raise UsageError("no files given")
  files: list[str] = []
  for argument in argv:
    if argument in ("--help", "-h"):
      print(docstring.strip())
      return None
    if argument == "--changed":
      files += changed_files(pathspecs)
    elif argument == "--all":
      files += all_files(pathspecs)
    elif argument in flags:
      flags[argument]()
    elif argument.startswith("-"):
      raise UsageError(f"unknown option: {argument} (try --help)")
    else:
      files.append(argument)
  return list(dict.fromkeys(files))


def find_executable(candidates: Sequence[str]) -> str | None:
  """The first candidate that is an executable file; a bare name is looked
  up on PATH."""
  for candidate in candidates:
    found = shutil.which(candidate)
    if found:
      return found
    if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
      return candidate
  return None


def run_tool_on_files(command: list[str], files: list[str]) -> int:
  """Runs a tool over files in batches, output passed through; the worst exit
  code, with a signal death (a negative code) counted as 2."""
  status = 0
  for start in range(0, len(files), FILES_PER_BATCH):
    batch = files[start : start + FILES_PER_BATCH]
    code = subprocess.run([*command, *batch], check=False).returncode
    status = max(status, 2 if code < 0 else code)
  return status


def main_wrapper(run: Callable[[list[str]], int]) -> None:
  """Runs a wrapper's body from the repo root; UsageError exits 2."""
  os.chdir(REPO_ROOT)
  try:
    sys.exit(run(sys.argv[1:]))
  except UsageError as error:
    print(f"ERROR: {error}", file=sys.stderr)
    sys.exit(2)
