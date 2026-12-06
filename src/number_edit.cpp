#include "dcc/number_edit.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <utility>

namespace dcc {

double snap_number(const NumberField &field, double value, bool ctrl,
                   bool shift) {
    if (!ctrl || value == field.minimum || value == field.maximum)
        return value;
    double range = field.maximum - field.minimum;
    // Tens are too coarse for location or scale, but right for angles.
    if (!(range < 21.0) && !field.degrees)
        range = 20.0;
    const double unit = range < 2.1 ? 0.1 : range < 21.0 ? 1.0 : 10.0;
    const double snap = shift ? unit * 0.1 : unit;
    return std::round(value / snap) * snap;
}

NumberDrag::NumberDrag(const NumberField &field, double value, double press_x)
    : field_(field), original_(value), value_(value), start_(value),
      press_x_(press_x) {}

double NumberDrag::update(double x, bool ctrl, bool shift) {
    if (!dragging_) {
        const double moved = x - press_x_;
        if (std::abs(moved) <= kNumberDragThreshold)
            return value_;
        // The motion inside the threshold is not part of the drag.
        dragging_ = true;
        x0_ = press_x_ + std::copysign(kNumberDragThreshold, moved);
        shift_ = shift;
    }
    if (shift != shift_) {
        shift_ = shift;
        start_ = value_;
        x0_ = x;
    }
    const double per_pixel =
        (field_.step > 0.0 ? field_.step : 0.01) * (shift ? 0.1 : 1.0);
    double v =
        snap_number(field_, start_ + (x - x0_) * per_pixel, ctrl, shift);
    if (v < field_.minimum) {
        x0_ -= (field_.minimum - v) / per_pixel;
        v = field_.minimum;
    } else if (v > field_.maximum) {
        x0_ += (v - field_.maximum) / per_pixel;
        v = field_.maximum;
    }
    value_ = v;
    return value_;
}

double step_number(const NumberField &field, double value, int direction) {
    const double step = field.step > 0.0 ? field.step : 0.01;
    return std::clamp(value + (direction > 0 ? step : -step), field.minimum,
                      field.maximum);
}

namespace {

// Recursive descent over the grammar
//   sum     := product (('+' | '-') product)*
//   product := unary (('*' | '/' | '%') unary)*
//   unary   := ('+' | '-') unary | power
//   power   := atom (('^' | '**') unary)?
//   atom    := number | name | name '(' sum (',' sum)* ')' | '(' sum ')'
class Parser {
  public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<double> parse() {
        const auto v = sum();
        skip();
        if (!v || pos_ != text_.size() || !std::isfinite(*v))
            return std::nullopt;
        return v;
    }

  private:
    std::string_view text_;
    std::size_t pos_ = 0;

    void skip() {
        while (pos_ < text_.size() &&
               std::isspace(static_cast<unsigned char>(text_[pos_])) != 0)
            ++pos_;
    }
    bool eat(std::string_view token) {
        skip();
        if (text_.substr(pos_).starts_with(token)) {
            pos_ += token.size();
            return true;
        }
        return false;
    }
    [[nodiscard]] char peek() {
        skip();
        return pos_ < text_.size() ? text_[pos_] : '\0';
    }

    std::optional<double> sum() {
        auto v = product();
        while (v) {
            if (eat("+")) {
                const auto r = product();
                v = r ? std::optional(*v + *r) : std::nullopt;
            } else if (eat("-")) {
                const auto r = product();
                v = r ? std::optional(*v - *r) : std::nullopt;
            } else {
                break;
            }
        }
        return v;
    }

    std::optional<double> product() {
        auto v = unary();
        while (v) {
            // "**" is a power, read by power() below unary().
            if (peek() == '*' && !text_.substr(pos_).starts_with("**")) {
                ++pos_;
                const auto r = unary();
                v = r ? std::optional(*v * *r) : std::nullopt;
            } else if (eat("/")) {
                const auto r = unary();
                v = r && *r != 0.0 ? std::optional(*v / *r) : std::nullopt;
            } else if (eat("%")) {
                const auto r = unary();
                v = r && *r != 0.0 ? std::optional(std::fmod(*v, *r))
                                   : std::nullopt;
            } else {
                break;
            }
        }
        return v;
    }

    std::optional<double> unary() {
        if (eat("-")) {
            const auto v = unary();
            return v ? std::optional(-*v) : std::nullopt;
        }
        if (eat("+"))
            return unary();
        return power();
    }

    std::optional<double> power() {
        const auto base = atom();
        if (base && (eat("**") || eat("^"))) {
            const auto exponent = unary();
            return exponent ? std::optional(std::pow(*base, *exponent))
                            : std::nullopt;
        }
        return base;
    }

    std::optional<double> number() {
        const char *begin = text_.data() + pos_;
        const char *end = text_.data() + text_.size();
        const char *p = begin;
        const auto digits = [&] {
            const char *from = p;
            while (p < end && std::isdigit(static_cast<unsigned char>(*p)))
                ++p;
            return p > from;
        };
        bool any = digits();
        if (p < end && *p == '.') {
            ++p;
            any = digits() || any;
        }
        if (!any)
            return std::nullopt;
        if (p < end && (*p == 'e' || *p == 'E')) {
            const char *mark = p++;
            if (p < end && (*p == '+' || *p == '-'))
                ++p;
            if (!digits())
                p = mark; // a lone "e" is not an exponent
        }
        // strtod needs a terminated string; the literal is short.
        const std::string literal(begin, p);
        pos_ += literal.size();
        return std::strtod(literal.c_str(), nullptr);
    }

    std::optional<double> atom() {
        const char c = peek();
        if (c == '(') {
            ++pos_;
            const auto v = sum();
            return v && eat(")") ? v : std::nullopt;
        }
        if (std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.')
            return number();
        std::size_t end = pos_;
        while (end < text_.size() &&
               (std::isalnum(static_cast<unsigned char>(text_[end])) != 0 ||
                text_[end] == '_'))
            ++end;
        if (end == pos_)
            return std::nullopt;
        const auto name = text_.substr(pos_, end - pos_);
        pos_ = end;
        if (peek() != '(')
            return constant(name);
        ++pos_;
        std::array<double, 2> args{};
        std::size_t count = 0;
        do {
            const auto v = sum();
            if (!v || count == args.size())
                return std::nullopt;
            args[count++] = *v;
        } while (eat(","));
        if (!eat(")"))
            return std::nullopt;
        return call(name, args, count);
    }

    static std::optional<double> constant(std::string_view name) {
        if (name == "pi")
            return std::numbers::pi;
        if (name == "tau")
            return 2.0 * std::numbers::pi;
        if (name == "e")
            return std::numbers::e;
        return std::nullopt;
    }

    static std::optional<double> call(std::string_view name,
                                      const std::array<double, 2> &a,
                                      std::size_t count) {
        if (count == 2) {
            if (name == "min")
                return std::min(a[0], a[1]);
            if (name == "max")
                return std::max(a[0], a[1]);
            return std::nullopt;
        }
        using Fn = double (*)(double);
        static constexpr std::array<std::pair<std::string_view, Fn>, 13>
            kFunctions{{
                {"sqrt", [](double x) { return std::sqrt(x); }},
                {"abs", [](double x) { return std::abs(x); }},
                {"floor", [](double x) { return std::floor(x); }},
                {"ceil", [](double x) { return std::ceil(x); }},
                {"round", [](double x) { return std::round(x); }},
                {"sin", [](double x) { return std::sin(x); }},
                {"cos", [](double x) { return std::cos(x); }},
                {"tan", [](double x) { return std::tan(x); }},
                {"asin", [](double x) { return std::asin(x); }},
                {"acos", [](double x) { return std::acos(x); }},
                {"atan", [](double x) { return std::atan(x); }},
                {"exp", [](double x) { return std::exp(x); }},
                {"log", [](double x) { return std::log(x); }},
            }};
        if (name == "log10")
            return std::log10(a[0]);
        for (const auto &[fn_name, fn] : kFunctions)
            if (fn_name == name)
                return fn(a[0]);
        return std::nullopt;
    }
};

} // namespace

std::optional<double> evaluate_number(std::string_view text) {
    return Parser(text).parse();
}

std::string number_edit_text(double value) {
    if (!std::isfinite(value))
        return "0";
    char text[64];
    std::snprintf(text, sizeof text, "%.6f", value);
    std::string s = text;
    while (!s.empty() && s.back() == '0')
        s.pop_back();
    if (!s.empty() && s.back() == '.')
        s.pop_back();
    if (s == "-0")
        s = "0";
    return s;
}

} // namespace dcc
