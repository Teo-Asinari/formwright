#pragma once

#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace dcc {

// Blender's number-field rules, without a window: how a drag maps to a value,
// Ctrl snapping, Shift precision, typed expressions and the text a field
// shows when typing starts. The viewport's fields hold one NumberDrag while a
// press is down and ask the functions here for every value they set.
//
// The behaviour follows Blender's interface_handlers.cc
// (ui_numedit_but_NUM, ui_numedit_apply_snapf), read through BUI's C port as
// a specification. No code is taken from either; see docs/BUI_REFERENCE.md.

struct NumberField {
    double minimum = -std::numeric_limits<double>::infinity();
    double maximum = std::numeric_limits<double>::infinity();
    // Value per pixel of drag, and per Ctrl+wheel notch.
    double step = 0.01;
    // Angles keep Ctrl snapping to tens over a wide range; other unbounded
    // fields (location, scale) snap to units.
    bool degrees = false;
};

// Pixels a press must travel before it is a drag rather than a click.
inline constexpr double kNumberDragThreshold = 3.0;

// Ctrl snaps (Ctrl+Shift finer) by the field's range, as Blender does; a
// value at a limit stays there.
[[nodiscard]] double snap_number(const NumberField &field, double value,
                                 bool ctrl, bool shift);

// One press on a field: a click until the pointer passes the threshold, then
// a drag whose value moves one step per pixel (a tenth with Shift).
class NumberDrag {
  public:
    NumberDrag(const NumberField &field, double value, double press_x);

    // The value for the pointer at `x`. While still a click the value is
    // unchanged. Pressing or releasing Shift restarts from where the value
    // is, so it never jumps; past a limit the start moves with the pointer,
    // so dragging back responds at once.
    double update(double x, bool ctrl, bool shift);

    [[nodiscard]] bool dragging() const noexcept { return dragging_; }
    [[nodiscard]] double original() const noexcept { return original_; }
    [[nodiscard]] double value() const noexcept { return value_; }

  private:
    NumberField field_;
    double original_, value_, start_, press_x_, x0_{};
    bool dragging_ = false, shift_ = false;
};

// One Ctrl+wheel notch up (`direction` > 0) or down, clamped.
[[nodiscard]] double step_number(const NumberField &field, double value,
                                 int direction);

// A typed value: arithmetic with + - * / % ^ (or **), parentheses, unary
// signs, the constants pi, tau and e, and sqrt, abs, floor, ceil, round,
// sin, cos, tan, asin, acos, atan, exp, log, log10, min and max. Returns
// nothing for text that is not one finite number.
[[nodiscard]] std::optional<double> evaluate_number(std::string_view text);

// The text a field shows when typing begins: the value at full precision
// without trailing zeros ("0.5", "12", "-3.25").
[[nodiscard]] std::string number_edit_text(double value);

} // namespace dcc
