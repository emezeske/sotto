#!/usr/bin/env -S uv run --script
"""Exercise the deployment transaction without starting the actual daemon.

Usage:
  uv run scripts/run_test.py
"""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import run


class InstallTest(unittest.TestCase):
  def setUp(self) -> None:
    root = Path(self.enterContext(tempfile.TemporaryDirectory()))
    self.bin = root / "installed"
    self.release = root / "release"
    self.folder = root / "staging"
    for folder in (self.bin, self.release, self.folder):
      folder.mkdir()
    for name in run.FILES:
      (self.bin / name).write_bytes(b"previous")
      (self.release / name).write_bytes(b"new")
    self.stop = Mock(return_value=True)
    self.start = Mock()
    self.launch = Mock()
    self.enterContext(
      patch.multiple(
        run,
        BIN=self.bin,
        RELEASE=self.release,
        stop=self.stop,
        start=self.start,
        launch=self.launch,
      )
    )

  def check_files(self, expected: bytes) -> None:
    for name in run.FILES:
      self.assertEqual((self.bin / name).read_bytes(), expected)

  def test_missing_dll_leaves_running_daemon_alone(self) -> None:
    (self.release / "onnxruntime.dll").unlink()
    with self.assertRaises(FileNotFoundError):
      run.install(self.folder)
    self.stop.assert_not_called()
    self.check_files(b"previous")

  def test_shutdown_timeout_leaves_installation_alone(self) -> None:
    self.stop.side_effect = TimeoutError
    with self.assertRaises(TimeoutError):
      run.install(self.folder)
    self.start.assert_not_called()
    self.check_files(b"previous")

  def test_success_replaces_the_set(self) -> None:
    run.install(self.folder)
    self.check_files(b"new")
    self.start.assert_called_once()
    self.launch.assert_not_called()

  def test_startup_failure_restores_and_relaunches_previous_set(self) -> None:
    self.start.side_effect = RuntimeError("no capture")
    with (
      patch("sys.stderr"),
      self.assertRaisesRegex(RuntimeError, "no capture"),
    ):
      run.install(self.folder)
    self.check_files(b"previous")
    self.assertEqual(self.stop.call_count, 2)
    self.launch.assert_called_once()

  def test_partial_swap_restores_only_changed_files(self) -> None:
    def interrupt() -> bool:
      (self.folder / "sotto-transcribe.exe").unlink()
      return False

    self.stop.side_effect = interrupt
    with self.assertRaises(FileNotFoundError):
      run.install(self.folder)
    self.check_files(b"previous")
    self.start.assert_not_called()
    self.launch.assert_not_called()


class ShutdownTest(unittest.TestCase):
  def test_pending_startup_waits_for_window_before_closing(self) -> None:
    with (
      patch.object(run, "user32") as windows,
      patch.object(run, "running", side_effect=[True, True, False]),
      patch.object(run, "messages", return_value=b""),
      patch.object(run, "log_size", return_value=0),
      patch.object(run.time, "sleep"),
    ):
      windows.FindWindowW.side_effect = [None, 12]
      self.assertTrue(run.stop())
      windows.PostMessageW.assert_called_once_with(12, run.WM_CLOSE, 0, 0)

  def test_exit_during_startup_allows_rollback(self) -> None:
    with (
      patch.object(run, "user32") as windows,
      patch.object(run, "running", side_effect=[True, False]),
      patch.object(run, "log_size", return_value=0),
      patch.object(run.time, "sleep"),
    ):
      windows.FindWindowW.return_value = None
      self.assertFalse(run.stop())
      windows.PostMessageW.assert_not_called()


if __name__ == "__main__":
  unittest.main()
