// Node groups, as Blender has them: a world file's "groups" each hold nodes
// of their own between a Group Input and a Group Output, and a node of type
// "group" uses one. The renderers never see a group: before a graph is
// read, every instance is replaced by its group's nodes, renamed
// "instance/inner", with links to the Group Input rerouted to what the
// instance gives each input and links to "instance:output" to what the
// Group Output is given. A group may use other groups.

#include "world_graph_node.hpp"

#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace dcc::world {

namespace {

using json::Value;

constexpr int kDeepest = 16;

[[noreturn]] void fail(const std::string &node, const std::string &message) {
    throw std::invalid_argument("world node \"" + node + "\": " + message);
}

std::string type_of(const Value &node) {
    const Value *type = node.get("type");
    return type != nullptr && type->kind == json::Kind::string ? type->text
                                                               : std::string();
}

// The parameters of a node a link can be written into: every one a link
// can feed, and every input of a group instance.
bool linkable(const std::string &type, const std::string &key, ParamKind *kind,
              GroupParams params) {
    if (type == "group") {
        if (kind != nullptr)
            *kind = ParamKind::field_or_value;
        return key != "type" && key != "group";
    }
    for (const auto &p : params(type))
        if (p.name == key) {
            if (kind != nullptr)
                *kind = p.kind;
            return p.kind == ParamKind::number || p.kind == ParamKind::color ||
                   p.kind == ParamKind::field ||
                   p.kind == ParamKind::field_or_value;
        }
    return false;
}

struct Socket {
    std::string name;
    Value fallback;
};

// A group's inputs or outputs: [{"name", "socket", "default"}, ...].
std::vector<Socket> sockets_of(const std::string &group, const Value *list,
                               const char *what, bool image_constants) {
    std::vector<Socket> out;
    if (list == nullptr)
        return out;
    if (list->kind != json::Kind::array)
        throw std::invalid_argument("world group \"" + group + "\": \"" +
                                    what + "\" must be an array");
    if (list->items.size() > 256)
        throw std::length_error("group exceeds 256 sockets");
    std::set<std::string> names;
    for (const auto &item : list->items) {
        const Value *name = item.get("name");
        if (name == nullptr || name->kind != json::Kind::string ||
            name->text.empty() || !names.insert(name->text).second)
            throw std::invalid_argument("world group \"" + group +
                                        "\": each of \"" + what +
                                        "\" needs a unique \"name\"");
        const Value *fallback = item.get("default");
        Value value = fallback != nullptr ? *fallback : Value::of(0.0);
        const auto *socket = item.get("socket");
        if (!fallback && image_constants && socket &&
            socket->text == "color") {
            value = Value::array();
            value.items.assign(4, Value::of(0.0));
        }
        out.push_back({name->text, std::move(value)});
    }
    return out;
}

// Every link a node writes, renamed into an instance: "c" becomes
// "storm/c", "c:fac" "storm/c:fac".
Value renamed(const Value &node, const std::string &prefix,
              GroupParams params) {
    Value out = node;
    const auto type = type_of(node);
    for (auto &[key, v] : out.members)
        if (v.kind == json::Kind::string &&
            linkable(type, key, nullptr, params))
            v.text = prefix + v.text;
    return out;
}

// Replaces one instance with its group's nodes, into `out`; what links to
// its inputs and outputs read instead goes into `aliases`.
void expand(const std::string &name, const Value &instance,
            const Value *groups,
            std::vector<std::pair<std::string, Value>> &out,
            std::map<std::string, Value> &aliases, GroupParams params,
            bool image_constants) {
    const Value *group_name = instance.get("group");
    if (group_name == nullptr || group_name->kind != json::Kind::string)
        fail(name, "a group node needs \"group\", the name of a group");
    const Value *group =
        groups != nullptr ? groups->get(group_name->text) : nullptr;
    if (group == nullptr || group->kind != json::Kind::object)
        fail(name, "\"group\" names no group \"" + group_name->text + "\"");
    const auto &g = group_name->text;
    const auto inputs =
        sockets_of(g, group->get("inputs"), "inputs", image_constants);
    const auto outputs =
        sockets_of(g, group->get("outputs"), "outputs", image_constants);
    const Value *nodes = group->get("nodes");
    if (nodes == nullptr || nodes->kind != json::Kind::object)
        throw std::invalid_argument("world group \"" + g +
                                    "\": needs \"nodes\"");
    for (const auto &[key, v] : instance.members) {
        if (key == "type" || key == "group")
            continue;
        bool known = false;
        for (const auto &i : inputs)
            known = known || i.name == key;
        if (!known)
            fail(name, "group \"" + g + "\" has no input \"" + key + "\"");
    }
    const std::string prefix = name + "/";
    bool has_output = false;
    for (const auto &[inner, body] : nodes->members) {
        const auto type = type_of(body);
        if (type == "group_input") {
            // Its outputs are the instance's inputs.
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                const Value *given = instance.get(inputs[i].name);
                const Value bound =
                    given != nullptr ? *given : inputs[i].fallback;
                aliases[prefix + inner + ":" + inputs[i].name] = bound;
                if (i == 0)
                    aliases[prefix + inner] = bound;
            }
        } else if (type == "group_output") {
            if (has_output)
                fail(name, "group \"" + g + "\" has two group_output nodes");
            has_output = true;
            for (std::size_t o = 0; o < outputs.size(); ++o) {
                const Value *given = body.get(outputs[o].name);
                Value bound = given != nullptr ? *given : outputs[o].fallback;
                if (bound.kind == json::Kind::string)
                    bound.text = prefix + bound.text;
                aliases[name + ":" + outputs[o].name] = bound;
                if (o == 0)
                    aliases[name] = bound;
            }
        } else {
            if (out.size() >= 4096)
                throw std::length_error("expanded graph exceeds 4096 nodes");
            out.emplace_back(prefix + inner, renamed(body, prefix, params));
        }
    }
}

// A link's text after the aliases: another link, or a constant.
Value resolve(const std::map<std::string, Value> &aliases, Value v) {
    for (std::size_t hop = 0; hop <= aliases.size(); ++hop) {
        if (v.kind != json::Kind::string)
            return v;
        const auto at = aliases.find(v.text);
        if (at == aliases.end())
            return v;
        v = at->second;
    }
    throw std::invalid_argument("world graph: a group's input and output "
                                "lead round to each other");
}

// Whether a parameter can hold `v` itself rather than a link.
bool holds(ParamKind kind, const Value &v) {
    const bool number = v.kind == json::Kind::number;
    const bool triple = v.kind == json::Kind::array;
    switch (kind) {
    case ParamKind::number:
        return number;
    case ParamKind::color:
    case ParamKind::field_or_value:
        return number || triple;
    default:
        return false;
    }
}

// The parameters a node reads links through, in its order: a group
// instance's are its group's inputs.
std::vector<std::string> link_keys(const Value &node, const Value *groups) {
    std::vector<std::string> out;
    const auto type = type_of(node);
    if (type == "group") {
        const Value *name = node.get("group");
        const Value *group = groups != nullptr && name != nullptr
                                 ? groups->get(name->text)
                                 : nullptr;
        const Value *inputs =
            group != nullptr ? group->get("inputs") : nullptr;
        if (inputs != nullptr)
            for (const auto &s : inputs->items)
                if (const Value *n = s.get("name"))
                    out.push_back(n->text);
        return out;
    }
    if (type == "group_output") {
        for (const auto &[key, v] : node.members)
            if (key != "type")
                out.push_back(key);
        return out;
    }
    for (const auto &p : node_params(type))
        if (linkable(type, p.name, nullptr, node_params))
            out.push_back(p.name);
    return out;
}

void bypass_in(Value &nodes, const Value *groups) {
    const auto flag = [](const Value &node, const char *key) {
        const Value *v = node.get(key);
        return v != nullptr && v->kind == json::Kind::boolean && v->boolean;
    };
    // What each bypassed node passes on: its first linked input, if any.
    std::map<std::string, std::optional<std::string>> through;
    for (const auto &[name, body] : nodes.members) {
        const auto type = type_of(body);
        const bool fixed = type == "output" || type == "group_input" ||
                           type == "group_output";
        if (type != "reroute" && (fixed || !flag(body, "mute")))
            continue;
        auto &passed = through[name];
        for (const auto &key : link_keys(body, groups))
            if (const Value *v = body.get(key);
                v != nullptr && v->kind == json::Kind::string) {
                passed = v->text;
                break;
            }
    }
    // Through a chain of them to what is not bypassed.
    const auto resolve = [&](std::string text) -> std::optional<std::string> {
        for (std::size_t guard = 0; guard <= through.size(); ++guard) {
            const auto at = through.find(parse_link(text).node);
            if (at == through.end())
                return text;
            if (!at->second)
                return std::nullopt;
            text = *at->second;
        }
        return std::nullopt; // bypassed nodes reading each other
    };
    std::erase_if(nodes.members,
                  [&](const auto &m) { return through.contains(m.first); });
    for (auto &[name, body] : nodes.members) {
        for (const auto &key : link_keys(body, groups)) {
            const Value *v = body.get(key);
            if (v == nullptr || v->kind != json::Kind::string ||
                !through.contains(parse_link(v->text).node))
                continue;
            const auto now = resolve(v->text);
            for (auto &[k, value] : body.members)
                if (k == key && now)
                    value = Value::of(*now);
            if (!now)
                std::erase_if(body.members,
                              [&](const auto &m) { return m.first == key; });
        }
        std::erase_if(body.members, [](const auto &m) {
            return m.first == "mute" || m.first == "hide";
        });
    }
}

} // namespace

json::Value bypass_nodes(const json::Value &doc) {
    Value out = doc;
    const Value groups =
        doc.get("groups") != nullptr ? *doc.get("groups") : Value::object();
    for (auto &[key, v] : out.members) {
        if (key == "nodes" && v.kind == json::Kind::object)
            bypass_in(v, &groups);
        if (key == "groups" && v.kind == json::Kind::object)
            for (auto &[name, group] : v.members)
                for (auto &[part, nodes] : group.members)
                    if (part == "nodes" && nodes.kind == json::Kind::object)
                        bypass_in(nodes, &groups);
    }
    return out;
}

json::Value flatten_groups(const json::Value &doc, GroupParams params,
                           bool image_constants) {
    const Value *nodes = doc.get("nodes");
    if (nodes == nullptr || nodes->kind != json::Kind::object)
        return doc;
    const Value *groups = doc.get("groups");
    auto members = nodes->members;
    if (members.size() > 4096)
        throw std::length_error("graph exceeds 4096 nodes");
    for (int depth = 0;; ++depth) {
        bool any = false;
        for (const auto &[name, body] : members)
            any = any || type_of(body) == "group";
        if (!any)
            break;
        if (depth == kDeepest)
            throw std::invalid_argument(
                "world graph: groups nest more than 16 deep -- does a group "
                "use itself?");
        std::vector<std::pair<std::string, Value>> out;
        std::map<std::string, Value> aliases;
        for (const auto &[name, body] : members) {
            if (out.size() >= 4096)
                throw std::length_error("expanded graph exceeds 4096 nodes");
            if (type_of(body) == "group")
                expand(name, body, groups, out, aliases, params,
                       image_constants);
            else
                out.emplace_back(name, body);
        }
        // Links into instances and out of them now read what they stand
        // for; a constant goes into the parameter, or into a node of its
        // own where the parameter takes only links.
        std::vector<std::pair<std::string, Value>> constants;
        for (auto &[name, body] : out) {
            const auto type = type_of(body);
            for (auto &[key, v] : body.members) {
                ParamKind kind{};
                if (v.kind != json::Kind::string ||
                    !linkable(type, key, &kind, params))
                    continue;
                const std::string was = v.text;
                Value now = resolve(aliases, v);
                if (now.kind == json::Kind::string || holds(kind, now)) {
                    v = std::move(now);
                    continue;
                }
                std::string held = was;
                for (char &c : held)
                    if (c == ':')
                        c = '.';
                auto node = Value::object();
                node.set("type",
                         Value::of(std::string(
                             now.kind == json::Kind::number && !image_constants
                                 ? "value"
                                 : "rgb")));
                node.set(now.kind == json::Kind::number && !image_constants
                             ? "value"
                             : "color",
                         now);
                if (image_constants) {
                    if (now.kind == json::Kind::number) {
                        auto gray = Value::array();
                        gray.items.assign(3, now);
                        node.members.back().second = std::move(gray);
                    } else if (now.kind == json::Kind::array &&
                               now.items.size() == 4) {
                        node.set("alpha", now.items[3]);
                    }
                }
                constants.emplace_back(held, std::move(node));
                v = Value::of(held);
            }
        }
        for (auto &c : constants) {
            bool known = false;
            for (const auto &[name, body] : out)
                known = known || name == c.first;
            if (!known)
                out.push_back(std::move(c));
        }
        if (out.size() > 4096)
            throw std::length_error("expanded graph exceeds 4096 nodes");
        members = std::move(out);
    }
    Value flat = doc;
    for (auto &[key, v] : flat.members)
        if (key == "nodes")
            v.members = std::move(members);
    return flat;
}

} // namespace dcc::world
