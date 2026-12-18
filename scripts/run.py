#!/usr/bin/env -S uv run --script
"""Build, install and start Sotto, or ask the running copy to stop.

Usage:
  uv run scripts/run.py
  uv run scripts/run.py --stop

Build and stage first, so an unsuccessful build leaves the daemon running.
WM_CLOSE lets an active dictation finish. A timeout never forces termination.
"""

import argparse
import ctypes
import os
import shutil
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

from script_common import REPO_ROOT

from build import RELEASE, build

BIN = REPO_ROOT / "build"
FILES = (
  "sherpa-onnx-c-api.dll",
  "onnxruntime.dll",
  "onnxruntime_providers_shared.dll",
  "sotto-transcribe.exe",
  "sotto.exe",
)
LOG = Path(os.environ["LOCALAPPDATA"]) / "Sotto" / "sotto.log"
WM_CLOSE = 0x0010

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


def running() -> bool:
  listing = subprocess.run(
    ["tasklist", "/FI", "IMAGENAME eq sotto.exe", "/NH"],
    capture_output=True,
    check=True,
  )
  return b"sotto.exe" in listing.stdout.lower()


def log_size() -> int:
  return LOG.stat().st_size if LOG.is_file() else 0


def messages(offset: int) -> bytes:
  if not LOG.is_file():
    return b""
  with LOG.open("rb") as stream:
    stream.seek(offset)
    return stream.read()


def stop() -> bool:
  # A failed launch can still be starting or already tearing down its
  # window. Roll back only after the process has released its files.
  deadline = time.monotonic() + 10
  while not (window := user32.FindWindowW("SottoWindow", None)):
    if not running():
      return False
    if time.monotonic() >= deadline:
      raise TimeoutError("Sotto is running without a shutdown window")
    time.sleep(0.1)
  offset = log_size()
  if not user32.PostMessageW(window, WM_CLOSE, 0, 0):
    error = ctypes.WinError(ctypes.get_last_error())
    if not running():
      return False
    raise error
  deferred = False
  while running():
    if not deferred and b"Asked to stop during a dictation" in messages(offset):
      print("Waiting for the current dictation to finish.", flush=True)
      # A double-tap dictation can run for 30 minutes, plus final decode.
      deadline = time.monotonic() + 31 * 60
      deferred = True
    if time.monotonic() >= deadline:
      raise TimeoutError("Sotto did not exit after WM_CLOSE. See sotto.log.")
    time.sleep(0.2)
  return True


def launch() -> subprocess.Popen[bytes]:
  return subprocess.Popen(
    [str(BIN / "sotto.exe")],
    cwd=BIN,
    creationflags=subprocess.DETACHED_PROCESS
    | subprocess.CREATE_NEW_PROCESS_GROUP,
  )


def start() -> None:
  offset = log_size()
  child = launch()
  deadline = time.monotonic() + 30
  while time.monotonic() < deadline:
    if child.poll() is not None:
      raise RuntimeError(f"Sotto exited during startup ({child.returncode})")
    log = messages(offset)
    if b"Startup failed:" in log or b"Dictation failed:" in log:
      raise RuntimeError("Sotto failed to initialize. See sotto.log.")
    if b"Ready for dictation" in log and user32.FindWindowW(
      "SottoWindow", None
    ):
      return
    time.sleep(0.1)
  raise TimeoutError("Sotto did not report readiness within 30 seconds")


def install(folder: Path) -> None:
  previous = folder / "previous"
  previous.mkdir()
  for name in FILES:
    shutil.copy2(RELEASE / name, folder / name)
    if (BIN / name).exists():
      shutil.copy2(BIN / name, previous / name)
  restart_previous = stop()
  changed: list[str] = []
  try:
    for name in FILES:
      (folder / name).replace(BIN / name)
      changed.append(name)
    start()
  except BaseException:
    if len(changed) == len(FILES):
      stop()
    for name in reversed(changed):
      if (previous / name).exists():
        (previous / name).replace(BIN / name)
      else:
        (BIN / name).unlink()
    if restart_previous:
      launch()
      print("Restored and relaunched the previous Sotto.", file=sys.stderr)
    raise


def main() -> int:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument("--stop", action="store_true")
  if parser.parse_args().stop:
    stop()
    return 0
  status = build([])
  if status:
    return status
  with tempfile.TemporaryDirectory(dir=BIN, delete=False) as folder:
    try:
      install(Path(folder))
    except BaseException:
      print(
        f"Installation failed. Recovery files are in {folder}", file=sys.stderr
      )
      raise
    shutil.rmtree(folder)
  print("Sotto is ready for dictation.")
  return 0


if __name__ == "__main__":
  sys.exit(main())
