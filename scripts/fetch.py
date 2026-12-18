#!/usr/bin/env -S uv run --script
"""Fetch and verify the speech models or Windows runtime, keeping valid files.

Usage:
  uv run scripts/fetch.py
  uv run scripts/fetch.py --runtime    # done by Cargo
"""

import argparse
import hashlib
import tarfile
import urllib.request
from pathlib import Path

from script_common import REPO_ROOT

BASE = "https://github.com/k2-fsa/sherpa-onnx/releases/download"
MODEL = "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8"
RUNTIME = "sherpa-onnx-v2.0.4-win-x64-shared-MD-Release-no-tts-lib"
LIBRARIES = {
  "onnxruntime.dll": "422d776ab0e3218260f7f628fcb84606aaa5c21116f720c8619a6da5e0b2e0f9",
  "onnxruntime_providers_shared.dll": "0190137dee4933261c065c5d030c3568a68c7aa43cad942b4726a07011738bc2",
  "sherpa-onnx-c-api.dll": "ea2b0a61d57160b737360d27431921c5b306beb42215684ffe4494c9aee07e72",
  "sherpa-onnx-c-api.lib": "083bfed40e39b9ba9809c74a0d37101af0727875135624e3af8495a39e333cba",
}
PARAKEET = {
  "encoder.int8.onnx": "92a10bd9c23936ea0566c29f963bc57c2a5df4261b6a8921c39abea66557ca8b",
  "decoder.int8.onnx": "4d097bae3bac5c96018d5293ba39f1b657296102b142affda40378f38b020f41",
  "joiner.int8.onnx": "77a29f3e5ac7d37074e0af465391b80f314015d5b97f0f90c6c7767f1d56f428",
  "tokens.txt": "ec182b70dd42113aff6c5372c75cac58c952443eb22322f57bbd7f53977d497d",
  "test_wavs/0.wav": "5fceacff0315d49cb59fcc505bcecf1ed5f2f35c2897b1e65a59f30e5d922150",
}
SILERO = "9e2449e1087496d8d4caba907f23e0bd3f78d91fa552479bb9c23ac09cbb1fd6"


def ready(path: Path, digest: str) -> bool:
  if not path.is_file():
    return False
  with path.open("rb") as stream:
    return hashlib.file_digest(stream, "sha256").hexdigest() == digest


def install(data: bytes, path: Path, digest: str) -> None:
  if hashlib.sha256(data).hexdigest() != digest:
    raise ValueError(f"Unexpected SHA256 for {path}")
  path.parent.mkdir(parents=True, exist_ok=True)
  path.write_bytes(data)


def archive(url: str, prefix: str, root: Path, files: dict[str, str]) -> None:
  missing = {
    name for name, digest in files.items() if not ready(root / name, digest)
  }
  if not missing:
    return
  print(f"Fetching {url}")
  with (
    urllib.request.urlopen(url) as response,
    tarfile.open(fileobj=response, mode="r|bz2") as bundle,
  ):
    for member in bundle:
      name = member.name.removeprefix(prefix)
      if name in missing and member.isfile():
        source = bundle.extractfile(member)
        assert source is not None
        install(source.read(), root / name, files[name])
        missing.remove(name)
  if missing:
    raise ValueError(f"Missing from {url}: {sorted(missing)}")


def main() -> None:
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument("--runtime", action="store_true")
  if parser.parse_args().runtime:
    archive(
      f"{BASE}/v2.0.4/{RUNTIME}.tar.bz2",
      f"{RUNTIME}/lib/",
      REPO_ROOT / "build/runtime",
      LIBRARIES,
    )
    return
  root = REPO_ROOT / "models"
  vad = root / "silero_vad.onnx"
  if not ready(vad, SILERO):
    with urllib.request.urlopen(f"{BASE}/asr-models/{vad.name}") as response:
      install(response.read(), vad, SILERO)
  archive(
    f"{BASE}/asr-models/{MODEL}.tar.bz2", f"{MODEL}/", root / MODEL, PARAKEET
  )
  print(f"Models ready in {root}")


if __name__ == "__main__":
  main()
