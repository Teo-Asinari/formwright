#include "json_value.hpp"

#include <charconv>
#include <cstdio>
#include <stdexcept>

namespace dcc::json {
namespace {

class JsonReader {
  public:
    JsonReader(std::string_view text, const char *what)
        : text_(text), what_(what) {}
    Value document() {
        Value value = parse(0);
        skip();
        if (pos_ != text_.size())
            error("trailing characters");
        return value;
    }

  private:
    [[noreturn]] void error(const std::string &what) const {
        throw std::invalid_argument(std::string(what_) + " at byte " +
                                    std::to_string(pos_) + ": " + what);
    }
    void skip() {
        while (pos_ < text_.size() &&
               (text_[pos_] == ' ' || text_[pos_] == '\n' ||
                text_[pos_] == '\r' || text_[pos_] == '\t'))
            ++pos_;
    }
    bool take(char ch) {
        skip();
        if (pos_ < text_.size() && text_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }
    void expect(char ch) {
        if (!take(ch))
            error(std::string("expected '") + ch + "'");
    }
    std::string string() {
        expect('"');
        std::string out;
        while (true) {
            if (pos_ >= text_.size())
                error("unterminated string");
            const char ch = text_[pos_++];
            if (ch == '"')
                return out;
            if (ch != '\\') {
                out += ch;
                continue;
            }
            if (pos_ >= text_.size())
                error("unterminated escape");
            const char esc = text_[pos_++];
            switch (esc) {
            case 'n':
                out += '\n';
                break;
            case 't':
                out += '\t';
                break;
            case 'r':
                out += '\r';
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'u': {
                if (pos_ + 4 > text_.size())
                    error("short \\u escape");
                unsigned code = 0;
                const auto [p, ec] = std::from_chars(
                    text_.data() + pos_, text_.data() + pos_ + 4, code, 16);
                if (ec != std::errc{} || p != text_.data() + pos_ + 4)
                    error("bad \\u escape");
                pos_ += 4;
                if (code < 0x80) {
                    out += static_cast<char>(code);
                } else if (code < 0x800) {
                    out += static_cast<char>(0xC0 | (code >> 6));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                } else {
                    out += static_cast<char>(0xE0 | (code >> 12));
                    out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (code & 0x3F));
                }
                break;
            }
            default:
                out += esc;
            }
        }
    }
    Value parse(int depth) {
        if (depth > 64)
            error("nested too deeply");
        skip();
        if (pos_ >= text_.size())
            error("unexpected end");
        Value value;
        const char ch = text_[pos_];
        if (ch == '{') {
            ++pos_;
            value.kind = Kind::object;
            if (take('}'))
                return value;
            do {
                skip();
                std::string key = string();
                expect(':');
                value.members.emplace_back(std::move(key), parse(depth + 1));
            } while (take(','));
            expect('}');
        } else if (ch == '[') {
            ++pos_;
            value.kind = Kind::array;
            if (take(']'))
                return value;
            do
                value.items.push_back(parse(depth + 1));
            while (take(','));
            expect(']');
        } else if (ch == '"') {
            value.kind = Kind::string;
            value.text = string();
        } else if (text_.substr(pos_, 4) == "true") {
            pos_ += 4;
            value.kind = Kind::boolean;
            value.boolean = true;
        } else if (text_.substr(pos_, 5) == "false") {
            pos_ += 5;
            value.kind = Kind::boolean;
        } else if (text_.substr(pos_, 4) == "null") {
            pos_ += 4;
        } else {
            std::size_t end = pos_;
            while (end < text_.size() &&
                   (std::isdigit(static_cast<unsigned char>(text_[end])) ||
                    text_[end] == '-' || text_[end] == '+' ||
                    text_[end] == '.' || text_[end] == 'e' ||
                    text_[end] == 'E'))
                ++end;
            const auto [p, ec] = std::from_chars(
                text_.data() + pos_, text_.data() + end, value.number);
            if (ec != std::errc{} || p != text_.data() + end || end == pos_)
                error("bad number");
            pos_ = end;
            value.kind = Kind::number;
        }
        return value;
    }

    std::string_view text_;
    const char *what_;
    std::size_t pos_{};
};

} // namespace

Value parse(std::string_view text, const char *what) {
    return JsonReader(text, what).document();
}

std::string quote(std::string_view text) {
    std::string out = "\"";
    for (const char ch : text) {
        switch (ch) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(ch) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof buffer, "\\u%04x",
                              static_cast<unsigned>(ch));
                out += buffer;
            } else {
                out += ch;
            }
        }
    }
    return out + "\"";
}

std::string number(float v) {
    char buffer[32];
    const auto [end, ec] = std::to_chars(buffer, buffer + sizeof buffer, v);
    return ec == std::errc{} ? std::string(buffer, end) : std::string("0");
}

std::string dump(const Value &v, int indent) {
    const std::string pad(static_cast<std::size_t>(indent + 2), ' ');
    const std::string close(static_cast<std::size_t>(indent), ' ');
    switch (v.kind) {
    case Kind::null:
        return "null";
    case Kind::boolean:
        return v.boolean ? "true" : "false";
    case Kind::number:
        return number(static_cast<float>(v.number));
    case Kind::string:
        return quote(v.text);
    case Kind::array: {
        if (v.items.empty())
            return "[]";
        std::string out = "[\n";
        for (std::size_t i = 0; i < v.items.size(); ++i)
            out += pad + dump(v.items[i], indent + 2) +
                   (i + 1 < v.items.size() ? ",\n" : "\n");
        return out + close + "]";
    }
    case Kind::object: {
        if (v.members.empty())
            return "{}";
        std::string out = "{\n";
        for (std::size_t i = 0; i < v.members.size(); ++i)
            out += pad + quote(v.members[i].first) + ": " +
                   dump(v.members[i].second, indent + 2) +
                   (i + 1 < v.members.size() ? ",\n" : "\n");
        return out + close + "}";
    }
    }
    return "null";
}

} // namespace dcc::json
