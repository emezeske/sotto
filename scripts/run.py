#!/usr/bin/env -S uv run --script
"""Builds Sotto and (re)starts it.

Usage:
  uv run scripts/run.py           # stop the running Sotto, build, start
  uv run scripts/run.py --stop    # only stop it

A running Sotto is asked to quit by posting WM_CLOSE to its main window, so it
removes its tray icon and logs "Stopped". During a dictation it first finishes
and pastes it, which a hands-free dictation can take minutes to do; its log
says so, and this script waits. Otherwise, if it has not exited after ten
seconds it is killed, which is reported because it means shutdown hangs: a bug
to fix. The new build starts detached from this script.
"""

import ctypes
import os
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
LOG = Path(os.environ["LOCALAPPDATA"]) / "Sotto" / "sotto.log"
DEFERRED_STOP = "Asked to stop during a dictation"
# A double-tap dictation's 30-minute limit (until_told_maximum_minutes in
# config.h), and its transcription.
DICTATION_TIMEOUT_SECONDS = 31 * 60.0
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


def log_size() -> int:
  try:
    return LOG.stat().st_size
  except OSError:
    return 0


def deferred_since(offset: int) -> bool:
  """Whether Sotto logged, after offset, that it stops after a dictation."""
  try:
    with open(LOG, "rb") as log:
      log.seek(offset)
      return DEFERRED_STOP.encode() in log.read()
  except OSError:
    return False


def stop() -> None:
  window = user32.FindWindowW(WINDOW_CLASS, None)
  offset = log_size()
  if window:
    user32.PostMessageW(window, WM_CLOSE, 0, 0)
  started = time.monotonic()
  deadline = started + STOP_TIMEOUT_SECONDS
  announced = False
  while sotto_running() and time.monotonic() < deadline:
    time.sleep(0.2)
    if not announced and deferred_since(offset):
      print("Sotto is finishing a dictation; waiting until it is pasted.")
      deadline = started + DICTATION_TIMEOUT_SECONDS
      announced = True
  if sotto_running():
    print(
      f"Sotto did not exit within {deadline - started:g} s of WM_CLOSE; "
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
