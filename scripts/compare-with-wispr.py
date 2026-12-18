#!/usr/bin/env -S uv run --script
"""Runs Sotto's recognizer on exported Wispr Flow recordings and compares the
text with Wispr's own ASR.

Usage:
  uv run scripts/compare-with-wispr.py [--count 50] [--seed 1] [--show 10]

Word disagreement is measured against Wispr's raw ASR text (asrText), with
case and punctuation ignored, so it shows how far the two recognizers differ
rather than errors against a true reference. Run export-wispr-history.py and
build.py first.
"""

import argparse
import json
import os
import random
import re
import statistics
import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
TRANSCRIBER = REPO_ROOT / "build" / "cargo" / "release" / "sotto-transcribe.exe"
WISPR_EXPORT = Path(os.environ["LOCALAPPDATA"]) / "Sotto" / "wispr"


def words(text: str) -> list[str]:
  return re.findall(r"[a-z0-9']+", text.lower().replace("-", " "))


def edit_distance(reference: list[str], hypothesis: list[str]) -> int:
  previous = list(range(len(hypothesis) + 1))
  for i, reference_word in enumerate(reference, 1):
    current = [i]
    for j, hypothesis_word in enumerate(hypothesis, 1):
      current.append(
        min(
          previous[j] + 1,
          current[j - 1] + 1,
          previous[j - 1] + (reference_word != hypothesis_word),
        )
      )
    previous = current
  return previous[-1]


def percentile(values: list[float], fraction: float) -> float:
  ordered = sorted(values)
  return ordered[min(len(ordered) - 1, int(len(ordered) * fraction))]


def main() -> None:
  parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
  parser.add_argument("--count", type=int, default=50)
  parser.add_argument("--seed", type=int, default=1)
  parser.add_argument(
    "--show", type=int, default=10, help="worst disagreements to print"
  )
  parser.add_argument(
    "--vad-min-silence",
    type=float,
    help="seconds of silence that end a segment, instead of the default",
  )
  parser.add_argument(
    "--vad-max-speech",
    type=float,
    help="seconds after which a phrase ends at the next dip in speech",
  )
  parser.add_argument(
    "--no-dictionary",
    action="store_true",
    help="leave out dictionary.txt's replacements and hotwords",
  )
  parser.add_argument(
    "--greedy",
    action="store_true",
    help="decode with greedy search, unbiased, instead of the beam search",
  )
  arguments = parser.parse_args()
  transcriber_options = (
    ["--vad-min-silence", str(arguments.vad_min_silence)]
    if arguments.vad_min_silence is not None
    else []
  )
  if arguments.vad_max_speech is not None:
    transcriber_options += ["--vad-max-speech", str(arguments.vad_max_speech)]
  if arguments.no_dictionary:
    transcriber_options.append("--no-dictionary")
  if arguments.greedy:
    transcriber_options.append("--greedy")

  with open(WISPR_EXPORT / "history.jsonl", encoding="utf-8") as history:
    records = [json.loads(line) for line in history]
  candidates = [r for r in records if r.get("audio") and r.get("asrText")]
  sample = random.Random(arguments.seed).sample(
    candidates, min(arguments.count, len(candidates))
  )
  by_file = {Path(r["audio"]).name: r for r in sample}

  completed = subprocess.run(
    [
      str(TRANSCRIBER),
      *transcriber_options,
      *[str(WISPR_EXPORT / r["audio"]) for r in sample],
    ],
    capture_output=True,
    text=True,
    encoding="utf-8",
    check=False,
  )

  if completed.returncode or len(completed.stdout.splitlines()) != len(sample):
    raise SystemExit(
      f"Transcription incomplete. See sotto-transcribe.log (exit {completed.returncode})."
    )

  total_errors = 0
  total_words = 0
  finish_times: list[float] = []
  wispr_latencies: list[float] = []
  rows: list[tuple[float, str, str]] = []
  total_seconds = 0.0
  total_segments = 0
  for line in completed.stdout.splitlines():
    name, duration, segments, finish, text = (line.split("\t") + [""])[:5]
    total_seconds += float(duration.split()[0])
    total_segments += int(segments.split()[0])
    record = by_file[name]
    reference = words(record["asrText"])
    errors = edit_distance(reference, words(text))
    total_errors += errors
    total_words += len(reference)
    finish_times.append(float(finish.split()[1]))
    if record.get("e2eLatency"):
      wispr_latencies.append(record["e2eLatency"])
    rows.append((errors / max(1, len(reference)), record["asrText"], text))

  if not rows:
    print(completed.stderr)
    return
  disagreement = 100 * total_errors / max(1, total_words)
  print(f"{len(rows)} recordings, {total_words} words")
  print(f"word disagreement with Wispr ASR: {disagreement:.1f}%")
  print(
    f"a segment, and so new text while speaking, every "
    f"{total_seconds / max(1, total_segments):.1f} s of audio"
  )
  print(
    f"Sotto decode after end of audio: median "
    f"{statistics.median(finish_times):.0f} ms, "
    f"p90 {percentile(finish_times, 0.9):.0f} ms"
  )
  if wispr_latencies:
    print(
      f"Wispr end to end on the same clips: median "
      f"{statistics.median(wispr_latencies):.0f} ms, "
      f"p90 {percentile(wispr_latencies, 0.9):.0f} ms"
    )
  for rate, wispr_text, sotto_text in sorted(rows, reverse=True)[
    : arguments.show
  ]:
    print(f"\n{100 * rate:.0f}%\n  wispr: {wispr_text}\n  sotto: {sotto_text}")


if __name__ == "__main__":
  main()
