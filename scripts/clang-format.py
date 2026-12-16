#!/usr/bin/env -S uv run --script
"""Runs clang-format with the repo's .clang-format on the given C++ files. It
exists so nobody has to find the clang-format binary, which LLVM and Visual
Studio install off PATH.

Usage:
  uv run scripts/clang-format.py src/foo.cc [more files...]
  uv run scripts/clang-format.py --changed      # new/modified in src/
  uv run scripts/clang-format.py --all          # every .cc/.h in src/
  uv run scripts/clang-format.py --check [...]  # report, do not modify
                                                # (exits non-zero)

Formats in place by default.
"""

import sys

import script_common

PATHSPECS = ["src/*.cc", "src/*.h"]

VISUAL_STUDIO_LLVM = (
  "C:/Program Files/Microsoft Visual Studio/18/Community/VC/Tools/Llvm/bin"
)
CANDIDATES = [
  "C:/Program Files/LLVM/bin/clang-format.exe",
  f"{VISUAL_STUDIO_LLVM}/clang-format.exe",
  "clang-format",
]


def run(argv: list[str]) -> int:
  mode = {"check": False}
  files = script_common.select_files(
    argv, __doc__, PATHSPECS, {"--check": lambda: mode.update(check=True)}
  )
  if files is None:
    return 0
  clang_format = script_common.find_executable(CANDIDATES)
  if clang_format is None:
    raise script_common.UsageError(
      "clang-format not found. Install LLVM (https://releases.llvm.org/)."
    )
  if not files:
    print("No files to format.", file=sys.stderr)
    return 0
  flags = ["--dry-run", "--Werror"] if mode["check"] else ["-i"]
  return script_common.run_tool_on_files([clang_format, *flags], files)


if __name__ == "__main__":
  script_common.main_wrapper(run)
