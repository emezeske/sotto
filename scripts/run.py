#!/usr/bin/env -S uv run --script
"""Builds Sotto and (re)starts it.

Usage:
  uv run scripts/run.py           # stop the running Sotto, build, start
  uv run scripts/run.py --stop    # only stop it

A running Sotto is asked to quit by posting WM_CLOSE to its main window, the
same path as Quit in its tray menu, so it removes its tray icon and logs
"Stopped". If it has not exited after ten seconds it is killed, which is
reported because it means shutdown hangs: a bug to fix. The new build starts
detached from this script.
"""

import ctypes
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
EXECUTABLE = REPO_ROOT / "build" / "sotto.exe"
WINDOW_CLASS = "SottoWindow"
WM_CLOSE = 0x0010
STOP_TIMEOUT_SECONDS = 10.0

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.PostMessageW.argtypes = [
  wintypes.HWND,
  wintypes.UINT,
  wintypes.WPARAM,
  wintypes.LPARAM,
]
user32.PostMessageW.restype = wintypes.BOOL


def sotto_running() -> bool:
  listing = subprocess.run(
    ["tasklist", "/FI", "IMAGENAME eq sotto.exe", "/NH"],
    capture_output=True,
    text=True,
    check=False,
  )
  return "sotto.exe" in listing.stdout


def stop() -> None:
  window = user32.FindWindowW(WINDOW_CLASS, None)
  if window:
    user32.PostMessageW(window, WM_CLOSE, 0, 0)
  deadline = time.monotonic() + STOP_TIMEOUT_SECONDS
  while sotto_running() and time.monotonic() < deadline:
    time.sleep(0.2)
  if sotto_running():
    print(
      f"Sotto did not exit within {STOP_TIMEOUT_SECONDS:g} s of WM_CLOSE; "
      "killing it. Shutdown hangs: see the end of sotto.log.",
      file=sys.stderr,
    )
    subprocess.run(["taskkill", "/IM", "sotto.exe", "/F"], check=False)


def main(argv: list[str]) -> int:
  if argv[:1] in (["-h"], ["--help"]):
    print(__doc__.strip())
    return 0
  stop()
  if argv[:1] == ["--stop"]:
    return 0
  build = subprocess.run(
    ["uv", "run", "scripts/build.py"], cwd=REPO_ROOT, check=False
  )
  if build.returncode != 0:
    return build.returncode
  detached = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP
  subprocess.Popen(
    [str(EXECUTABLE)], cwd=EXECUTABLE.parent, creationflags=detached
  )
  print("Started Sotto.")
  return 0


if __name__ == "__main__":
  sys.exit(main(sys.argv[1:]))
