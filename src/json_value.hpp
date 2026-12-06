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

struct Value {
    Kind kind{};
    double number{};
    bool boolean{};
    std::string text;
    std::vector<Value> items;
    std::vector<std::pair<std::string, Value>> members;
    [[nodiscard]] const Value *get(std::string_view key) const {
        for (const auto &[k, v] : members)
            if (k == key)
                return &v;
        return nullptr;
    }
    static Value object() { return Value{Kind::object, {}, {}, {}, {}, {}}; }
    static Value array() { return Value{Kind::array, {}, {}, {}, {}, {}}; }
    static Value of(double v) {
        return Value{Kind::number, v, {}, {}, {}, {}};
    }
    static Value of(bool v) { return Value{Kind::boolean, {}, v, {}, {}, {}}; }
    static Value of(std::string v) {
        return Value{Kind::string, {}, {}, std::move(v), {}, {}};
    }
    Value &set(std::string key, Value value) {
        members.emplace_back(std::move(key), std::move(value));
        return *this;
    }
};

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
