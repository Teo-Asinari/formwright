#pragma once
// Internal: the small JSON document model the material and smart-material
// formats read and write. Not a public header.

#include "dcc/material_graph.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcc::json {

enum class Kind { null, boolean, number, string, array, object };

struct Member;

struct Value {
    Kind kind{};
    double number{};
    bool boolean{};
    std::string text;
    std::vector<Value> items;
    // A vector of the forward-declared Member, not of std::pair: a vector
    // may hold an incomplete element type, but std::pair<std::string, Value>
    // instantiates its constraints with Value still incomplete, which
    // libstdc++ 14 under Clang rejects. The bodies below wait for Member.
    std::vector<Member> members;
    [[nodiscard]] const Value *get(std::string_view key) const;
    static Value object();
    static Value array();
    static Value of(double v);
    static Value of(bool v);
    static Value of(std::string v);
    Value &set(std::string key, Value value);
};

// One member of a JSON object. Named like std::pair's, so `.first`,
// `.second` and structured bindings read the same.
struct Member {
    std::string first;
    Value second;
};

inline const Value *Value::get(std::string_view key) const {
    for (const auto &[k, v] : members)
        if (k == key)
            return &v;
    return nullptr;
}
inline Value Value::object() {
    return Value{Kind::object, {}, {}, {}, {}, {}};
}
inline Value Value::array() { return Value{Kind::array, {}, {}, {}, {}, {}}; }
inline Value Value::of(double v) {
    return Value{Kind::number, v, {}, {}, {}, {}};
}
inline Value Value::of(bool v) {
    return Value{Kind::boolean, {}, v, {}, {}, {}};
}
inline Value Value::of(std::string v) {
    return Value{Kind::string, {}, {}, std::move(v), {}, {}};
}
inline Value &Value::set(std::string key, Value value) {
    members.push_back(Member{std::move(key), std::move(value)});
    return *this;
}

// Throws std::invalid_argument naming `what` and the byte offset.
[[nodiscard]] Value parse(std::string_view text, const char *what);
// Two-space indented, members in insertion order.
[[nodiscard]] std::string dump(const Value &, int indent = 0);
[[nodiscard]] std::string quote(std::string_view text);
[[nodiscard]] std::string number(float v);

} // namespace dcc::json

namespace dcc {
// The material format's reader, from an already parsed document, so a
// smart material can embed graphs as objects.
[[nodiscard]] MaterialGraph material_graph_from_value(const json::Value &);
} // namespace dcc
