#!/usr/bin/env -S uv run --script
"""Runs clangd as a headless LSP server on the given files and prints the
diagnostics it publishes: the IDE's exact pipeline, with the same .clangd
configuration and build/compile_commands.json. Standalone clang-tidy ignores
.clangd, which is why this drives clangd instead.

Usage:
  uv run scripts/clang-tidy.py src/foo.cc [more files...]
  uv run scripts/clang-tidy.py --changed  # new/modified .cc/.h in src/
  uv run scripts/clang-tidy.py --all      # every .cc/.h in src/

clangd reports a diagnostic against the file it is in, so a warning inside a
header shows only when that header is passed too; --changed and --all do.

Requires build/compile_commands.json, which scripts/build.py produces.
Exits 1 if any diagnostic is reported, and 2 on bad usage or when clangd
reported nothing for a file, which was therefore not checked. Each batch of
files has at least a minute, and ten seconds per file.
"""

import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from pathlib import Path

import script_common

PATHSPECS = ["src/*.cc", "src/*.h"]

CLANGD_CANDIDATES = ["C:/Program Files/LLVM/bin/clangd.exe", "clangd"]

# clangd keeps every open file's preamble and AST in memory, so files are
# opened in batches and each batch closed before the next.
BATCH_SIZE = 32
INITIALIZE_TIMEOUT_SECONDS = 60.0
SHUTDOWN_TIMEOUT_SECONDS = 10

SEVERITIES = {1: "error", 2: "warning", 3: "info", 4: "hint"}


def path_to_uri(path: str) -> str:
  return Path(path).resolve().as_uri()


def uri_key(uri: str) -> str:
  # clangd spells URIs its own way (drive-letter case, which characters it
  # percent-encodes), so both sides are compared decoded and lowercased.
  return urllib.parse.unquote(uri).lower()


class LanguageServer:
  """clangd over stdio, speaking LSP's Content-Length framed JSON-RPC."""

  def __init__(self, clangd: str) -> None:
    # Killing clangd skips its preamble cleanup, so it gets a temp directory
    # of its own that is removed afterwards.
    self.temporary = tempfile.TemporaryDirectory(prefix="sotto-clangd-")
    self.process = subprocess.Popen(
      [
        clangd,
        "--compile-commands-dir=build",
        "--log=error",
        "--background-index=false",
        "--clang-tidy",
      ],
      stdin=subprocess.PIPE,
      stdout=subprocess.PIPE,
      stderr=subprocess.DEVNULL,
      bufsize=0,
      env={
        **os.environ,
        "TMP": self.temporary.name,
        "TEMP": self.temporary.name,
      },
    )
    assert self.process.stdin is not None
    assert self.process.stdout is not None
    self.stdin = self.process.stdin
    self.stdout = self.process.stdout
    # Windows has no select() on pipes, so a thread reads messages into a
    # queue the main loop can wait on with a timeout.
    self.messages: queue.Queue[dict | None] = queue.Queue()
    threading.Thread(target=self._read_all, daemon=True).start()

  def send(self, message: dict) -> None:
    body = json.dumps(message).encode("utf-8")
    self.stdin.write(f"Content-Length: {len(body)}\r\n\r\n".encode() + body)
    self.stdin.flush()

  def _read_one(self) -> dict | None:
    headers = b""
    while b"\r\n\r\n" not in headers:
      byte = self.stdout.read(1)
      if not byte:
        return None
      headers += byte
    length = 0
    for line in headers.decode("utf-8").split("\r\n"):
      if line.lower().startswith("content-length:"):
        length = int(line.split(":", 1)[1].strip())
    body = b""
    while len(body) < length:
      chunk = self.stdout.read(length - len(body))
      if not chunk:
        return None
      body += chunk
    return json.loads(body.decode("utf-8"))

  def _read_all(self) -> None:
    while (message := self._read_one()) is not None:
      self.messages.put(message)
    self.messages.put(None)

  def next_message(self, timeout: float) -> dict | None:
    """The next message, or None once clangd has exited. Raises queue.Empty
    on timeout."""
    return self.messages.get(timeout=timeout)

  def shutdown(self) -> None:
    self.process.kill()
    self.process.wait(timeout=SHUTDOWN_TIMEOUT_SECONDS)
    self.temporary.cleanup()


def check_batch(
  server: LanguageServer, files: list[str], diagnostics: dict[str, list[dict]]
) -> bool:
  """Opens files, records their diagnostics, and closes them; False if clangd
  exited."""
  for path in files:
    server.send(
      {
        "jsonrpc": "2.0",
        "method": "textDocument/didOpen",
        "params": {
          "textDocument": {
            "uri": path_to_uri(path),
            "languageId": "cpp",
            "version": 1,
            "text": Path(path).read_text(encoding="utf-8", errors="replace"),
          },
        },
      }
    )

  # clangd may publish several times per file; a file is done once its worker
  # reports idle after its last publish.
  pending = {uri_key(path_to_uri(path)) for path in files}
  idle: set[str] = set()
  deadline = time.monotonic() + max(60.0, 10.0 * len(files))
  alive = True
  while not (pending <= diagnostics.keys() and pending <= idle):
    if time.monotonic() > deadline:
      print("clangd timed out on a batch", file=sys.stderr)
      break
    try:
      message = server.next_message(timeout=0.5)
    except queue.Empty:
      continue
    if message is None:
      alive = False
      break
    params = message.get("params", {})
    key = uri_key(params.get("uri", ""))
    if key not in pending:
      continue
    if message.get("method") == "textDocument/publishDiagnostics":
      diagnostics[key] = params["diagnostics"]
      idle.discard(key)
    elif message.get("method") == "textDocument/clangd.fileStatus":
      if params.get("state") == "idle" and key in diagnostics:
        idle.add(key)
      else:
        idle.discard(key)

  # A partial publish is not a completed check.
  for key in pending - idle:
    diagnostics.pop(key, None)
  if alive:
    for path in files:
      server.send(
        {
          "jsonrpc": "2.0",
          "method": "textDocument/didClose",
          "params": {"textDocument": {"uri": path_to_uri(path)}},
        }
      )
  return alive


def collect_diagnostics(
  clangd: str, files: list[str]
) -> dict[str, list[dict]] | None:
  """Diagnostics per file URI key; None if clangd failed to initialize."""
  server = LanguageServer(clangd)
  try:
    server.send(
      {
        "jsonrpc": "2.0",
        "id": 1,
        "method": "initialize",
        "params": {
          "processId": os.getpid(),
          "rootUri": path_to_uri(str(script_common.REPO_ROOT)),
          "initializationOptions": {"clangdFileStatus": True},
          "capabilities": {"textDocument": {"publishDiagnostics": {}}},
        },
      }
    )
    deadline = time.monotonic() + INITIALIZE_TIMEOUT_SECONDS
    while True:
      try:
        message = server.next_message(
          timeout=max(0.0, deadline - time.monotonic())
        )
      except queue.Empty:
        print("clangd timed out initializing", file=sys.stderr)
        return None
      if message is None:
        print("clangd exited initializing", file=sys.stderr)
        return None
      if message.get("id") == 1 and "result" in message:
        break
    server.send({"jsonrpc": "2.0", "method": "initialized", "params": {}})

    diagnostics: dict[str, list[dict]] = {}
    for start in range(0, len(files), BATCH_SIZE):
      if not check_batch(
        server, files[start : start + BATCH_SIZE], diagnostics
      ):
        print("clangd exited mid-run", file=sys.stderr)
        break
    return diagnostics
  finally:
    server.shutdown()


def run(argv: list[str]) -> int:
  files = script_common.select_files(argv, __doc__, PATHSPECS, {})
  if files is None:
    return 0
  clangd = script_common.find_executable(CLANGD_CANDIDATES)
  if clangd is None:
    raise script_common.UsageError("clangd not found. Install LLVM.")
  if not Path("build/compile_commands.json").is_file():
    raise script_common.UsageError(
      "build/compile_commands.json missing; run uv run scripts/build.py first."
    )
  missing = [path for path in files if not os.path.isfile(path)]
  if missing:
    raise script_common.UsageError(f"no such file: {', '.join(missing)}")
  if not files:
    print("No .cc/.h files to check.", file=sys.stderr)
    return 0

  files = sorted(files)
  print(f"Running clangd on {len(files)} file(s)...", flush=True)
  absolute = [os.path.abspath(path) for path in files]
  diagnostics = collect_diagnostics(clangd, absolute)
  if diagnostics is None:
    return 2

  total = 0
  unanswered = 0
  for path, absolute_path in zip(files, absolute, strict=True):
    key = uri_key(path_to_uri(absolute_path))
    if key not in diagnostics:
      print(f"  [no result] {path}")
      unanswered += 1
      continue
    found = diagnostics[key]
    if not found:
      print(f"  [clean] {path}")
      continue
    print(f"  [issues] {path}")
    for diagnostic in found:
      start = diagnostic.get("range", {}).get("start", {})
      line = start.get("line", 0) + 1
      column = start.get("character", 0) + 1
      severity = SEVERITIES.get(diagnostic.get("severity", 2), "warning")
      source = diagnostic.get("source", "")
      code = diagnostic.get("code", "")
      tag = f"[{source}:{code}]" if source or code else ""
      message = diagnostic.get("message", "")
      print(f"    {path}:{line}:{column}: {severity}: {message} {tag}")
      total += 1

  print(f"\nclangd summary: {total} diagnostic(s)")
  if unanswered:
    print(f"clangd reported nothing for {unanswered} file(s); not checked.")
    return 2
  return 1 if total else 0


if __name__ == "__main__":
  script_common.main_wrapper(run)
