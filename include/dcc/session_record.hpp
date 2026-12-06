#pragma once
// Session recording: what a sculptor did, as a stream of timestamped events
// -- strokes with every pointer sample, the brush and view they were made
// with, camera moves between them, mode switches, undo, saves -- for
// replaying work and for building training data from it.
//
// A session is one JSON object per line. While recording the lines go to
// `<name>.jsonl` and are flushed as they are written, so a crash loses at
// most the stroke in progress; closing compresses the file to
// `<name>.jsonl.zst` (zstd, one frame) and removes the plain one. Each
// session names the project snapshot it started from, so every state it
// passed through can be rebuilt by replaying it. docs/SESSION_FORMAT.md
// describes the events.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcc::rec {

// A JSON object built field by field. Only what sessions need: numbers,
// strings, booleans, arrays of numbers and nested objects.
class Json {
  public:
    Json &num(std::string_view key, double value);
    Json &integer(std::string_view key, std::int64_t value);
    Json &boolean(std::string_view key, bool value);
    Json &str(std::string_view key, std::string_view value);
    Json &nums(std::string_view key, const std::vector<double> &values);
    Json &object(std::string_view key, const Json &value);
    // A raw JSON value, already encoded (e.g. an array of arrays).
    Json &raw(std::string_view key, std::string_view encoded);
    [[nodiscard]] std::string text() const;

  private:
    void key(std::string_view k);
    std::string body_;
};

[[nodiscard]] std::string quote(std::string_view text);
// A compact number: up to 6 significant digits, no trailing zeros.
[[nodiscard]] std::string number(double value);

class SessionLog {
  public:
    // Starts `<dir>/<name>.jsonl`, creating `dir`. Throws when it cannot.
    SessionLog(const std::filesystem::path &dir, const std::string &name);
    ~SessionLog();
    SessionLog(const SessionLog &) = delete;
    SessionLog &operator=(const SessionLog &) = delete;

    void write(const Json &event);
    // Compresses the log and returns the compressed file's path.
    std::filesystem::path close();
    [[nodiscard]] std::size_t events() const { return events_; }
    [[nodiscard]] const std::filesystem::path &path() const { return path_; }

  private:
    std::filesystem::path path_;
    std::ofstream out_;
    std::size_t events_{};
    bool closed_{};
};

struct Field;

// A parsed JSON value: enough to read sessions back. Missing keys and wrong
// types read as the fallback, so an older or newer session still loads.
struct Value {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind{Kind::null};
    bool flag{};
    double number{};
    std::string text;
    std::vector<Value> items;
    // In file order. A vector of a forward-declared Field, not a map or a
    // vector of std::pair: a vector may hold an incomplete element type, but
    // std::pair<std::string, Value> instantiates with Value still incomplete,
    // which newer libstdc++ (GCC 14) rejects.
    std::vector<Field> fields;

    [[nodiscard]] const Value &operator[](std::string_view key) const;
    [[nodiscard]] const Value &operator[](std::size_t index) const;
    [[nodiscard]] double num(double fallback = 0.0) const;
    [[nodiscard]] bool yes(bool fallback = false) const;
    [[nodiscard]] const std::string &str() const;
    [[nodiscard]] std::size_t size() const { return items.size(); }
    [[nodiscard]] bool has(std::string_view key) const;
};

// One member of a JSON object.
struct Field {
    std::string key;
    Value value;
};

// Throws std::runtime_error on malformed text.
[[nodiscard]] Value parse(std::string_view text);

// Every line of a session, from either form (plain or compressed).
[[nodiscard]] std::vector<std::string>
read_session_lines(const std::filesystem::path &path);

} // namespace dcc::rec
