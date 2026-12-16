#!/usr/bin/env -S uv run --script
"""Copies everything Wispr Flow keeps locally into Sotto's data folder.

Usage:
  uv run scripts/export-wispr-history.py [--output DIR]

Writes, under %LOCALAPPDATA%\\Sotto\\wispr by default:
  history.jsonl   every dictation with every column Wispr stores: the raw ASR
                  text, the formatted text, what was pasted, the text as later
                  edited in the app (editedTextUnbounded, editDistance...),
                  the context sent to Wispr's LLM (additionalContext: the text
                  around the cursor, open file names, dictionary words), the
                  app, the microphone and the latencies. Empty fields are left
                  out.
  audio/          the recordings, one WAV per dictation that still has one.
  dictionary.json the dictionary, including words Wispr learned from edits.
  snippets.json   snippets and replacements, from the latest dictation's
                  context.
  settings.json   Wispr's own settings and usage statistics.
  tables/         every other table with rows in it.

Wispr deletes audio after about two weeks, so run this regularly: audio
already exported is kept. The database is opened read-only, so Wispr Flow can
stay running.
"""

import argparse
import json
import os
import sqlite3
from pathlib import Path

WISPR_DIRECTORY = Path(os.environ["APPDATA"]) / "Wispr Flow"
DEFAULT_OUTPUT = Path(os.environ["LOCALAPPDATA"]) / "Sotto" / "wispr"

# Audio already exported to WAV, or a duplicate of it (opusChunks).
SKIPPED_HISTORY_COLUMNS = {"audio", "opusChunks", "builtInAudio", "screenshot"}
# Wispr's bookkeeping, with nothing about dictation in it.
SKIPPED_TABLES = {"History", "SequelizeMeta", "RemoteNotifications"}


def write_json(path: Path, value: object) -> None:
  path.write_text(
    json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8"
  )


def column_types(database: sqlite3.Connection, table: str) -> dict[str, str]:
  return {
    row[1]: row[2].upper()
    for row in database.execute(f'PRAGMA table_info("{table}")')
  }


def clean_value(value: object, declared_type: str) -> object:
  """A database value as JSON: JSON columns parsed, blobs summarized."""
  if isinstance(value, bytes):
    return f"<{len(value)} bytes>"
  if isinstance(value, str) and "JSON" in declared_type:
    try:
      return json.loads(value)
    except json.JSONDecodeError:
      return value
  return value


def is_empty(value: object) -> bool:
  return value is None or value in ("", "null", {}, [])


def export_history(database: sqlite3.Connection, output: Path) -> dict:
  audio_directory = output / "audio"
  audio_directory.mkdir(parents=True, exist_ok=True)
  types = column_types(database, "History")
  columns = [name for name in types if name not in SKIPPED_HISTORY_COLUMNS]
  selected = ", ".join(f'"{name}"' for name in columns)
  cursor = database.execute(
    f'SELECT {selected}, audio FROM History ORDER BY "timestamp"'
  )
  rows = 0
  new_audio = 0
  latest_context: dict = {}
  with open(output / "history.jsonl", "w", encoding="utf-8", newline="\n") as f:
    for row in cursor:
      record = {
        name: clean_value(value, types[name])
        for name, value in zip(columns, row[:-1], strict=True)
        if not is_empty(value)
      }
      audio = row[-1]
      audio_file = audio_directory / f"{record['transcriptEntityId']}.wav"
      if audio and audio[:4] == b"RIFF" and not audio_file.exists():
        audio_file.write_bytes(audio)
        new_audio += 1
      if audio_file.exists():
        record["audio"] = f"audio/{audio_file.name}"
      context = record.get("additionalContext")
      if isinstance(context, dict):
        latest_context = context
      f.write(json.dumps(record, ensure_ascii=False) + "\n")
      rows += 1
  audio_total = sum(1 for _ in audio_directory.glob("*.wav"))
  print(f"{rows} dictations, {audio_total} with audio ({new_audio} new)")
  return latest_context


def export_tables(database: sqlite3.Connection, output: Path) -> None:
  tables_directory = output / "tables"
  tables_directory.mkdir(exist_ok=True)
  tables = [
    row[0]
    for row in database.execute(
      "SELECT name FROM sqlite_master WHERE type = 'table'"
    )
  ]
  for table in tables:
    if table in SKIPPED_TABLES:
      continue
    types = column_types(database, table)
    rows = [
      {
        name: clean_value(value, types[name])
        for name, value in zip(types, row, strict=True)
        if not is_empty(value)
      }
      for row in database.execute(f'SELECT * FROM "{table}"')
    ]
    if not rows:
      continue
    if table == "Dictionary":
      write_json(output / "dictionary.json", rows)
      print(f"{len(rows)} dictionary entries")
      continue
    with open(
      tables_directory / f"{table}.jsonl", "w", encoding="utf-8", newline="\n"
    ) as f:
      f.writelines(json.dumps(row, ensure_ascii=False) + "\n" for row in rows)
    print(f"{len(rows)} rows of {table}")


def export_settings(latest_context: dict, output: Path) -> None:
  preferences = latest_context.get("request_preferences", {})
  write_json(
    output / "snippets.json",
    {
      "snippets": preferences.get("snippets_personal", {}),
      "replacements": preferences.get("replacements_personal", {}),
    },
  )
  config = json.loads(
    (WISPR_DIRECTORY / "config.json").read_text(encoding="utf-8")
  )
  preferences = config.get("prefs", {})
  write_json(
    output / "settings.json",
    {
      "settings": preferences.get("user", {}),
      "statistics": preferences.get("cache", {}).get("statistics", {}),
    },
  )


def main() -> None:
  parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
  parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
  output = parser.parse_args().output
  output.mkdir(parents=True, exist_ok=True)
  database_path = (WISPR_DIRECTORY / "flow.sqlite").as_posix()
  database = sqlite3.connect(f"file:{database_path}?mode=ro", uri=True)
  latest_context = export_history(database, output)
  export_tables(database, output)
  export_settings(latest_context, output)
  print(f"-> {output}")


if __name__ == "__main__":
  main()
