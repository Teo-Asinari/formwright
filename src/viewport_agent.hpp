#pragma once
// The agent's named properties (src/viewport_agent_props.cpp): what the
// panels edit, readable and settable by name through the agent inbox
// (src/viewport_agent.cpp, docs/AGENT_DRIVEN_WORKFLOW.md).
#include "viewport_app.hpp"

#include <functional>
#include <string>
#include <vector>

namespace formwright_viewport {

struct AgentProp {
    std::string name;
    std::string about; // the value's form: a range, or the choices
    // The value as JSON text.
    std::function<std::string()> get;
    // Sets it as the panel would, side effects and undo included; an error,
    // or empty when set.
    std::function<std::string(const dcc::rec::Value &)> set;
};

// Built afresh on each call: layers, cameras and the theme's rows change.
[[nodiscard]] std::vector<AgentProp> agent_props(Viewport &v);
// The same, built at most once a frame, for drawing panels. Not for event
// handlers: a click can change the list, and the next frame rebuilds it.
[[nodiscard]] const std::vector<AgentProp> &frame_props(Viewport &v);

// A parsed value back as JSON text, in one spelling whatever wrote it.
[[nodiscard]] std::string agent_json_text(const dcc::rec::Value &value);

} // namespace formwright_viewport
