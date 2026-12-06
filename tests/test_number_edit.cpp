#include "dcc/number_edit.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void expect(bool ok, const std::string &what) {
    if (!ok)
        throw std::runtime_error(what);
}

void near(double got, double want, const std::string &what) {
    if (std::abs(got - want) > 1e-9)
        throw std::runtime_error(what + ": got " + std::to_string(got) +
                                 ", want " + std::to_string(want));
}

void expressions() {
    const auto value = [](const char *text) {
        const auto v = dcc::evaluate_number(text);
        if (!v)
            throw std::runtime_error(std::string("rejected ") + text);
        return *v;
    };
    near(value("1.5"), 1.5, "plain number");
    near(value(" -.25 "), -0.25, "leading point and spaces");
    near(value("2*3+4"), 10.0, "precedence");
    near(value("2*(3+4)"), 14.0, "parentheses");
    near(value("2^3^2"), 512.0, "power is right-associative");
    near(value("2**3"), 8.0, "Python power");
    near(value("-2^2"), -4.0, "unary minus binds looser than power");
    near(value("10 % 4"), 2.0, "remainder");
    near(value("1e3"), 1000.0, "exponent");
    near(value("pi/2"), 1.5707963267948966, "pi");
    near(value("sqrt(16) + max(1, 3)"), 7.0, "functions");
    near(value("90 - 45/2"), 67.5, "division");
    for (const char *bad : {"", "1+", "(1", "1)", "2e", "foo", "1/0", "abc(2)",
                            "min(1)", "sqrt(1,2)", "sqrt(-1)", "1 2"})
        expect(!dcc::evaluate_number(bad),
               std::string("accepted invalid text: ") + bad);
}

void edit_text() {
    expect(dcc::number_edit_text(0.5) == "0.5", "0.5");
    expect(dcc::number_edit_text(12.0) == "12", "whole number");
    expect(dcc::number_edit_text(-3.25) == "-3.25", "negative");
    expect(dcc::number_edit_text(-0.0000001) == "0", "negative zero");
    expect(dcc::number_edit_text(1.0 / 3.0) == "0.333333", "six places");
}

void snapping() {
    dcc::NumberField unit{0.0, 1.0, 0.002, false};
    near(dcc::snap_number(unit, 0.437, true, false), 0.4, "0..1 Ctrl");
    near(dcc::snap_number(unit, 0.437, true, true), 0.44, "0..1 Ctrl+Shift");
    near(dcc::snap_number(unit, 0.437, false, false), 0.437, "no Ctrl");
    near(dcc::snap_number(unit, 1.0, true, false), 1.0, "at a limit");

    dcc::NumberField ten{0.0, 10.0, 0.02, false};
    near(dcc::snap_number(ten, 4.37, true, false), 4.0, "0..10 Ctrl");
    near(dcc::snap_number(ten, 4.37, true, true), 4.4, "0..10 Ctrl+Shift");

    dcc::NumberField location{-1e5, 1e5, 0.01, false};
    near(dcc::snap_number(location, 4.37, true, false), 4.0,
         "wide ranges snap to units");
    dcc::NumberField angle{-1e5, 1e5, 0.5, true};
    near(dcc::snap_number(angle, 47.0, true, false), 50.0,
         "angles snap to tens");
    near(dcc::snap_number(angle, 47.4, true, true), 47.0,
         "angles snap to degrees with Shift");
}

void dragging() {
    const dcc::NumberField field{0.0, 1.0, 0.01, false};
    {
        dcc::NumberDrag d(field, 0.5, 100.0);
        near(d.update(102.0, false, false), 0.5, "inside the threshold");
        expect(!d.dragging(), "a click until the threshold is passed");
        // Crossing the threshold starts from its edge: no jump.
        near(d.update(104.0, false, false), 0.51, "first pixel past it");
        expect(d.dragging(), "now a drag");
        near(d.update(113.0, false, false), 0.6, "one step per pixel");
        near(d.update(93.0, false, false), 0.4, "and back");
        near(d.original(), 0.5, "the original is kept for Esc");
    }
    {
        dcc::NumberDrag d(field, 0.5, 0.0);
        near(d.update(13.0, false, false), 0.6, "ten pixels");
        // Shift restarts from here: the value holds, then moves a tenth.
        near(d.update(13.0, false, true), 0.6, "Shift does not jump");
        near(d.update(23.0, false, true), 0.61, "a tenth with Shift");
        near(d.update(23.0, false, false), 0.61, "releasing Shift holds");
        near(d.update(33.0, false, false), 0.71, "full speed again");
    }
    {
        dcc::NumberDrag d(field, 0.9, 0.0);
        near(d.update(53.0, false, false), 1.0, "clamped at the limit");
        // The start followed the pointer, so turning back responds now.
        near(d.update(43.0, false, false), 0.9, "back from past the limit");
    }
    {
        dcc::NumberDrag d(field, 0.5, 0.0);
        near(d.update(-7.0, true, false), 0.5, "Ctrl snaps the drag");
        near(d.update(-13.0, true, false), 0.4, "to tenths in 0..1");
    }
}

void stepping() {
    const dcc::NumberField field{0.0, 1.0, 0.25, false};
    near(dcc::step_number(field, 0.5, 1), 0.75, "a notch up");
    near(dcc::step_number(field, 0.5, -1), 0.25, "a notch down");
    near(dcc::step_number(field, 0.9, 1), 1.0, "clamped");
}

} // namespace

int main() {
    try {
        expressions();
        edit_text();
        snapping();
        dragging();
        stepping();
        std::cout << "number edit passed\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
