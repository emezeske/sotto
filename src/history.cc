#include "history.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <format>
#include <fstream>
#include <system_error>

#include "config.h"
#include "log.h"
#include "ogg_opus.h"

namespace sotto {

namespace {

// Enough of the end of history.jsonl to hold the latest few dictations,
// however long the file grows.
constexpr auto kRecentTailBytes = std::streamoff{64} * 1024;

void AppendUtf8(std::string& text, uint32_t code_point) {
  if (code_point < 0x80) {
    text += static_cast<char>(code_point);
  } else if (code_point < 0x800) {
    text += static_cast<char>(0xC0 | (code_point >> 6U));
    text += static_cast<char>(0x80 | (code_point & 0x3FU));
  } else if (code_point < 0x10000) {
    text += static_cast<char>(0xE0 | (code_point >> 12U));
    text += static_cast<char>(0x80 | ((code_point >> 6U) & 0x3FU));
    text += static_cast<char>(0x80 | (code_point & 0x3FU));
  } else {
    text += static_cast<char>(0xF0 | (code_point >> 18U));
    text += static_cast<char>(0x80 | ((code_point >> 12U) & 0x3FU));
    text += static_cast<char>(0x80 | ((code_point >> 6U) & 0x3FU));
    text += static_cast<char>(0x80 | (code_point & 0x3FU));
  }
}

std::optional<uint32_t> ParseHex4(std::string_view json, size_t position) {
  if (position + 4 > json.size()) {
    return std::nullopt;
  }
  auto value = uint32_t{0};
  const auto* begin = json.data() + position;
  const auto [end, error] = std::from_chars(begin, begin + 4, value, 16);
  if (error != std::errc{} || end != begin + 4) {
    return std::nullopt;
  }
  return value;
}

}  // namespace

std::string JsonString(std::string_view text) {
  auto json = std::string{"\""};
  for (const auto c : text) {
    switch (c) {
      case '"':
        json += "\\\"";
        break;
      case '\\':
        json += "\\\\";
        break;
      case '\n':
        json += "\\n";
        break;
      case '\r':
        json += "\\r";
        break;
      case '\t':
        json += "\\t";
        break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          json += std::format("\\u{:04x}", static_cast<unsigned char>(c));
        } else {
          json += c;
        }
    }
  }
  return json + "\"";
}

std::optional<std::string> JsonStringField(std::string_view json,
                                           std::string_view key) {
  const auto marker = std::format(R"("{}":")", key);
  const auto start = json.find(marker);
  if (start == std::string_view::npos) {
    return std::nullopt;
  }
  auto value = std::string{};
  for (auto position = start + marker.size(); position < json.size();
       ++position) {
    const auto c = json[position];
    if (c == '"') {
      return value;
    }
    if (c != '\\') {
      value += c;
      continue;
    }
    if (++position >= json.size()) {
      return std::nullopt;
    }
    switch (json[position]) {
      case '"':
      case '\\':
      case '/':
        value += json[position];
        break;
      case 'b':
        value += '\b';
        break;
      case 'f':
        value += '\f';
        break;
      case 'n':
        value += '\n';
        break;
      case 'r':
        value += '\r';
        break;
      case 't':
        value += '\t';
        break;
      case 'u': {
        auto code_point = ParseHex4(json, position + 1);
        if (!code_point.has_value()) {
          return std::nullopt;
        }
        position += 4;
        // A character outside the BMP is a surrogate pair of escapes.
        const auto is_high_surrogate =
            *code_point >= 0xD800 && *code_point < 0xDC00;
        if (is_high_surrogate && json.substr(position + 1, 2) == "\\u") {
          const auto low = ParseHex4(json, position + 3);
          if (low.has_value() && *low >= 0xDC00 && *low < 0xE000) {
            code_point =
                0x10000 + ((*code_point - 0xD800) << 10U) + (*low - 0xDC00);
            position += 6;
          }
        }
        AppendUtf8(value, *code_point);
        break;
      }
      default:
        return std::nullopt;
    }
  }
  return std::nullopt;
}

History::History(std::filesystem::path directory)
    : directory_(std::move(directory)), writer_([this] { Run(); }) {
  auto error = std::error_code{};
  std::filesystem::create_directories(directory_ / "audio", error);
  if (error) {
    Log("History: creating {} failed: {}", directory_.string(),
        error.message());
  }
  LoadRecent();
}

History::~History() {
  {
    const auto lock = std::scoped_lock{mutex_};
    stopping_ = true;
  }
  changed_.notify_all();
  writer_.join();
}

void History::Enqueue(Write write) {
  {
    const auto lock = std::scoped_lock{mutex_};
    writes_.push_back(std::move(write));
  }
  changed_.notify_all();
}

bool History::Flush(std::chrono::milliseconds timeout) {
  auto lock = std::unique_lock{mutex_};
  return changed_.wait_for(lock, timeout,
                           [this] { return writes_.empty() && !writing_; });
}

void History::Run() {
  for (;;) {
    auto write = Write{};
    {
      auto lock = std::unique_lock{mutex_};
      changed_.wait(lock, [this] { return stopping_ || !writes_.empty(); });
      // Stopping still drains the queue: nothing recorded is lost.
      if (writes_.empty()) {
        return;
      }
      write = std::move(writes_.front());
      writes_.pop_front();
      writing_ = true;
    }
    if (!write.audio_path.empty()) {
      static_cast<void>(WriteOggOpus(write.audio_path, write.audio));
    }
    auto stream = std::ofstream{directory_ / write.file,
                                std::ios::app | std::ios::binary};
    stream << write.line;
    if (!stream) {
      Log("History: appending to {} failed", write.file);
    }
    {
      const auto lock = std::scoped_lock{mutex_};
      writing_ = false;
    }
    changed_.notify_all();
  }
}

void History::LoadRecent() {
  auto stream = std::ifstream{directory_ / "history.jsonl",
                              std::ios::binary | std::ios::ate};
  if (!stream) {
    return;
  }
  const auto size = static_cast<std::streamoff>(stream.tellg());
  const auto start = std::max(std::streamoff{0}, size - kRecentTailBytes);
  stream.seekg(start);
  auto tail = std::string(static_cast<size_t>(size - start), '\0');
  stream.read(tail.data(), static_cast<std::streamsize>(tail.size()));

  auto texts = std::vector<std::string>{};
  auto line_start = size_t{0};
  // Reading from mid-file starts mid-line; that partial line is skipped.
  if (start > 0) {
    line_start = tail.find('\n');
    line_start = line_start == std::string::npos ? tail.size() : line_start + 1;
  }
  while (line_start < tail.size()) {
    auto line_end = tail.find('\n', line_start);
    if (line_end == std::string::npos) {
      line_end = tail.size();
    }
    auto text = JsonStringField(
        std::string_view{tail}.substr(line_start, line_end - line_start),
        "text");
    if (text.has_value()) {
      texts.push_back(std::move(*text));
    }
    line_start = line_end + 1;
  }
  const auto count = std::min(texts.size(), kRecentCount);
  recent_.assign(texts.rbegin(),
                 texts.rbegin() + static_cast<ptrdiff_t>(count));
}

std::string History::Record(const HistoryEntry& entry) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(
      std::chrono::system_clock::now());
  // Millisecond precision makes the name unique; %S prints the fraction.
  const auto id = std::format("{:%Y%m%dT%H%M%S}Z", now);
  const auto audio_file = "audio/" + id + ".opus";

  const auto duration_seconds =
      entry.audio != nullptr
          ? static_cast<double>(entry.audio->size()) / kSampleRate
          : 0.0;
  const auto line = std::format(
      "{{\"id\":{},\"timestamp\":\"{:%Y-%m-%dT%H:%M:%S}Z\",\"app\":{},"
      "\"text\":{},\"asrText\":{},\"pasted\":{},\"pressedEnter\":{},"
      "\"audio\":{},"
      "\"durationSeconds\":{:.3f},\"segments\":{},\"holdMs\":{:.0f},"
      "\"finishMs\":{:.1f},\"releaseToInsertMs\":{:.1f}}}\n",
      JsonString(id), now, JsonString(entry.app), JsonString(entry.text),
      JsonString(entry.raw_text), entry.pasted, entry.pressed_enter,
      JsonString(audio_file), duration_seconds, entry.segment_count,
      entry.hold_milliseconds, entry.finish_milliseconds,
      entry.release_to_insert_milliseconds);
  auto write = Write{.file = "history.jsonl", .line = line};
  if (entry.audio != nullptr) {
    write.audio_path = directory_ / audio_file;
    write.audio = *entry.audio;
  }
  Enqueue(std::move(write));

  recent_.push_front(entry.text);
  if (recent_.size() > kRecentCount) {
    recent_.pop_back();
  }
  return id;
}

void History::RecordEdit(const EditEntry& entry) {
  const auto kind = entry.kind.has_value()
                        ? JsonString(EditKindName(*entry.kind))
                        : std::string{"null"};
  Enqueue({.file = "edits.jsonl",
           .line = std::format(
               "{{\"id\":{},\"editedText\":{},\"kind\":{},"
               "\"endReason\":{},\"watchedSeconds\":{:.1f}}}\n",
               JsonString(entry.id), JsonString(entry.edited_text), kind,
               JsonString(entry.end_reason), entry.watched_seconds)});
}

}  // namespace sotto
