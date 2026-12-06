#include "dcc/session_record.hpp"

#include "zstd.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <sstream>
#include <stdexcept>

namespace dcc::rec {

std::string quote(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += c;
            }
        }
    }
    return out + "\"";
}

std::string number(double value) {
    if (!std::isfinite(value))
        return "0";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.6g", value);
    return buf;
}

void Json::key(std::string_view k) {
    if (!body_.empty())
        body_ += ',';
    body_ += quote(k);
    body_ += ':';
}

Json &Json::num(std::string_view k, double value) {
    key(k);
    body_ += number(value);
    return *this;
}

Json &Json::integer(std::string_view k, std::int64_t value) {
    key(k);
    body_ += std::to_string(value);
    return *this;
}

Json &Json::boolean(std::string_view k, bool value) {
    key(k);
    body_ += value ? "true" : "false";
    return *this;
}

Json &Json::str(std::string_view k, std::string_view value) {
    key(k);
    body_ += quote(value);
    return *this;
}

Json &Json::nums(std::string_view k, const std::vector<double> &values) {
    key(k);
    body_ += '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i)
            body_ += ',';
        body_ += number(values[i]);
    }
    body_ += ']';
    return *this;
}

Json &Json::object(std::string_view k, const Json &value) {
    key(k);
    body_ += value.text();
    return *this;
}

Json &Json::raw(std::string_view k, std::string_view encoded) {
    key(k);
    body_ += encoded;
    return *this;
}

std::string Json::text() const { return "{" + body_ + "}"; }

SessionLog::SessionLog(const std::filesystem::path &dir,
                       const std::string &name) {
    std::filesystem::create_directories(dir);
    path_ = dir / (name + ".jsonl");
    out_.open(path_, std::ios::binary | std::ios::trunc);
    if (!out_)
        throw std::runtime_error("cannot write " + path_.string());
}

SessionLog::~SessionLog() {
    try {
        close();
    } catch (...) {
        // The plain log stays, readable, if compressing it fails.
    }
}

void SessionLog::write(const Json &event) {
    if (closed_)
        return;
    out_ << event.text() << '\n';
    out_.flush();
    ++events_;
}

std::filesystem::path SessionLog::close() {
    if (closed_)
        return path_;
    closed_ = true;
    out_.close();
    std::ifstream in(path_, std::ios::binary);
    const std::string plain{std::istreambuf_iterator<char>(in), {}};
    in.close();
    std::string packed(ZSTD_compressBound(plain.size()), '\0');
    // Level 9: sessions are text, written once and read many times.
    const auto size = ZSTD_compress(packed.data(), packed.size(), plain.data(),
                                    plain.size(), 9);
    if (ZSTD_isError(size))
        throw std::runtime_error("cannot compress the session");
    packed.resize(size);
    auto compressed = path_;
    compressed += ".zst";
    {
        std::ofstream out(compressed, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(packed.data(),
                               static_cast<std::streamsize>(packed.size())))
            throw std::runtime_error("cannot write " + compressed.string());
    }
    std::filesystem::remove(path_);
    path_ = compressed;
    return path_;
}

namespace {

const Value kNull{};

struct Parser {
    std::string_view s;
    std::size_t p{};

    [[noreturn]] void fail(const char *what) const {
        throw std::runtime_error(std::string("session JSON: ") + what +
                                 " at " + std::to_string(p));
    }
    void space() {
        while (p < s.size() &&
               (s[p] == ' ' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r'))
            ++p;
    }
    bool take(char c) {
        space();
        if (p < s.size() && s[p] == c) {
            ++p;
            return true;
        }
        return false;
    }
    std::string string() {
        if (!take('"'))
            fail("expected a string");
        std::string out;
        while (p < s.size() && s[p] != '"') {
            char c = s[p++];
            if (c == '\\' && p < s.size()) {
                const char e = s[p++];
                switch (e) {
                case 'n':
                    c = '\n';
                    break;
                case 't':
                    c = '\t';
                    break;
                case 'r':
                    c = '\r';
                    break;
                case 'u': {
                    if (p + 4 > s.size())
                        fail("short escape");
                    const auto code =
                        std::stoul(std::string(s.substr(p, 4)), nullptr, 16);
                    p += 4;
                    c = code < 0x80 ? static_cast<char>(code) : '?';
                    break;
                }
                default:
                    c = e;
                }
            }
            out += c;
        }
        if (!take('"'))
            fail("unterminated string");
        return out;
    }
    Value value(int depth = 0) {
        if (depth > 64)
            fail("nested too deep");
        space();
        if (p >= s.size())
            fail("unexpected end");
        Value v;
        const char c = s[p];
        if (c == '{') {
            ++p;
            v.kind = Value::Kind::object;
            if (take('}'))
                return v;
            do {
                auto k = string();
                if (!take(':'))
                    fail("expected ':'");
                auto item = value(depth + 1);
                v.fields.push_back(Field{std::move(k), std::move(item)});
            } while (take(','));
            if (!take('}'))
                fail("expected '}'");
        } else if (c == '[') {
            ++p;
            v.kind = Value::Kind::array;
            if (take(']'))
                return v;
            do
                v.items.push_back(value(depth + 1));
            while (take(','));
            if (!take(']'))
                fail("expected ']'");
        } else if (c == '"') {
            v.kind = Value::Kind::string;
            v.text = string();
        } else if (s.substr(p, 4) == "true" || s.substr(p, 5) == "false") {
            v.kind = Value::Kind::boolean;
            v.flag = s[p] == 't';
            p += v.flag ? 4 : 5;
        } else if (s.substr(p, 4) == "null") {
            p += 4;
        } else {
            const auto start = p;
            while (p < s.size() &&
                   (std::isdigit(static_cast<unsigned char>(s[p])) ||
                    s[p] == '-' || s[p] == '+' || s[p] == '.' || s[p] == 'e' ||
                    s[p] == 'E'))
                ++p;
            if (p == start)
                fail("unexpected character");
            v.kind = Value::Kind::number;
            v.number = std::strtod(
                std::string(s.substr(start, p - start)).c_str(), nullptr);
        }
        return v;
    }
};

} // namespace

const Value &Value::operator[](std::string_view key) const {
    for (const auto &[k, v] : fields)
        if (k == key)
            return v;
    return kNull;
}

const Value &Value::operator[](std::size_t index) const {
    return index < items.size() ? items[index] : kNull;
}

double Value::num(double fallback) const {
    return kind == Kind::number ? number : fallback;
}

bool Value::yes(bool fallback) const {
    return kind == Kind::boolean ? flag : fallback;
}

const std::string &Value::str() const { return text; }

bool Value::has(std::string_view key) const {
    for (const auto &field : fields)
        if (field.key == key)
            return true;
    return false;
}

Value parse(std::string_view text) {
    Parser parser{text};
    auto v = parser.value();
    parser.space();
    if (parser.p != text.size())
        parser.fail("trailing text");
    return v;
}

std::vector<std::string>
read_session_lines(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot read " + path.string());
    std::string bytes{std::istreambuf_iterator<char>(in), {}};
    if (path.extension() == ".zst") {
        const auto size = ZSTD_getFrameContentSize(bytes.data(), bytes.size());
        if (size == ZSTD_CONTENTSIZE_ERROR || size == ZSTD_CONTENTSIZE_UNKNOWN)
            throw std::runtime_error("not a compressed session");
        std::string plain(static_cast<std::size_t>(size), '\0');
        const auto got = ZSTD_decompress(plain.data(), plain.size(),
                                         bytes.data(), bytes.size());
        if (ZSTD_isError(got) || got != plain.size())
            throw std::runtime_error("corrupt compressed session");
        bytes = std::move(plain);
    }
    std::vector<std::string> lines;
    std::istringstream stream(bytes);
    for (std::string line; std::getline(stream, line);)
        if (!line.empty())
            lines.push_back(std::move(line));
    return lines;
}

} // namespace dcc::rec
